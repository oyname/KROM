// =============================================================================
// KROM Engine - addons/animation/AnimationSystem.cpp
// =============================================================================
#include "AnimationSystem.hpp"
#include <utility>
#include "animation/AnimationEvaluator.hpp"
#include "animation/AnimationSampler.hpp"
#include "animation/RootMotion.hpp"
#include "animation/SkeletonPoseEvaluator.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "ecs/Components.hpp"
#include "ecs/HierarchyState.hpp"
#include "ecs/World.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>
#include <unordered_map>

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
        const auto* parent = std::as_const(world).Get<ParentComponent>(entity);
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
    const std::vector<engine::animation::BonePose> rest = engine::animation::SkeletonPoseEvaluator::RestPose(skeleton);
    std::vector<engine::animation::BonePose> localPoses =
        engine::animation::AnimationSampler::SampleForSkeleton(
            clip, sampleTime, skeleton.bones.size(), &rest);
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

// Additive layers: what `pose` changes against `reference`, so that
// AddPoseChange(reference, change, 1) gives `pose` again. The turn is kept in
// the parent's space (Unreal: ConvertTransformToAdditive, target * base^-1), so
// it has the same direction on a bone the base holds differently.
BonePose PoseChange(const BonePose& reference, const BonePose& pose) noexcept
{
    const auto ratio = [](float value, float by) { return std::abs(by) > 1e-6f ? value / by : 1.f; };
    BonePose r;
    r.position = pose.position - reference.position;
    r.rotation = (pose.rotation * reference.rotation.Normalized().Conjugate()).Normalized();
    r.scale    = {ratio(pose.scale.x, reference.scale.x), ratio(pose.scale.y, reference.scale.y),
                  ratio(pose.scale.z, reference.scale.z)};
    return r;
}

// `weight` of a change on top of a pose: position added, the turn applied on
// top of the pose's own (in the parent's space), scale multiplied.
BonePose AddPoseChange(const BonePose& below, const BonePose& change, float weight) noexcept
{
    const BonePose part = weight >= 1.f ? change : MixPose(BonePose{}, change, weight);
    BonePose r;
    r.position = below.position + part.position;
    r.rotation = (part.rotation * below.rotation).Normalized();
    r.scale    = {below.scale.x * part.scale.x, below.scale.y * part.scale.y, below.scale.z * part.scale.z};
    return r;
}

// Writes the channels of a clip into the pose slots; slots without a channel keep
// what is in `pose` (the rest pose). `slots` maps channel -> slot (the animated
// object in node mode, the bone of the channel's name in a controller's skeleton
// mode); without it the channel's targetIndex is the slot (bone index).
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

// A skin below an animator that has an animator of its own follows that one
// (older scenes gave every skinned mesh its own animator).
bool HasOwnAnimator(const ecs::World& world, EntityID skin, EntityID owner)
{
    return skin != owner && world.Has<AnimationPlayerComponent>(skin);
}

// The skin driven by a player: its own, else the first one below it. Further
// skins of the same skeleton show its pose (ShareSkinPose).
EntityID FindDrivenSkin(const ecs::World& world, EntityID owner, const assets::AssetRegistry& registry)
{
    if (const auto* skin = std::as_const(world).Get<SkinComponent>(owner); skin && registry.skeletons.Get(skin->skeleton))
        return owner;
    EntityID found = NULL_ENTITY;
    world.View<SkinComponent>([&](EntityID id, const SkinComponent& skin) {
        if (!found.IsValid() && registry.skeletons.Get(skin.skeleton) && !HasOwnAnimator(world, id, owner) &&
            IsSelfOrDescendant(world, id, owner))
            found = id;
    });
    return found;
}

// One animator poses a whole model, like Unity's Animator with several skinned
// mesh renderers or Unreal's leader pose: every skin below it on the same
// skeleton (a body and its separate joints, clothes) gets the palette of the
// driven skin, so the parts can never run apart.
void ShareSkinPose(ecs::World& world, EntityID owner, EntityID driven)
{
    const auto* source = std::as_const(world).Get<SkinComponent>(driven);
    if (!source)
        return;
    world.View<SkinComponent>([&](EntityID id, SkinComponent& skin) {
        if (id == driven || skin.skeleton != source->skeleton || HasOwnAnimator(world, id, owner) ||
            !IsSelfOrDescendant(world, id, owner))
            return;
        skin.bonePalette = source->bonePalette;
    });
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
    const auto* parent = std::as_const(world).Get<ParentComponent>(entity);
    EntityID current = parent ? parent->parent : NULL_ENTITY;
    for (uint32_t depth = 0u; current.IsValid() && depth < 1024u; ++depth)
    {
        if (const auto* owner = std::as_const(world).Get<AnimationPlayerComponent>(current); owner && owner->HasController())
            return true;
        const auto* next = std::as_const(world).Get<ParentComponent>(current);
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
        if (const auto* tf = std::as_const(world).Get<TransformComponent>(current))
        {
            matrix = math::Mat4::TRS(tf->localPosition, tf->localRotation, tf->localScale) * matrix;
            rotation = tf->localRotation * rotation;
        }
        const auto* parent = std::as_const(world).Get<ParentComponent>(current);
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
        if (const auto* tf = std::as_const(world).Get<TransformComponent>(current))
            rotation = tf->localRotation * rotation;
        const auto* parent = std::as_const(world).Get<ParentComponent>(current);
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

const assets::SkeletonAsset* FindAnimatorSkeleton(const ecs::World& world, const assets::AssetRegistry& registry, EntityID animator)
{
    const EntityID skinEntity = animator.IsValid() && world.IsAlive(animator) ? FindDrivenSkin(world, animator, registry) : NULL_ENTITY;
    const auto* skin = skinEntity.IsValid() ? std::as_const(world).Get<SkinComponent>(skinEntity) : nullptr;
    return skin ? registry.skeletons.Get(skin->skeleton) : nullptr;
}

void AnimationSystem::SetAssetSources(const std::filesystem::path& assetRoot,
                                      std::function<bool(const std::string&)> importClip)
{
    m_controllers.SetAssetRoot(assetRoot);
    m_retargetMaps.SetAssetRoot(assetRoot);
    m_convertedClips.clear();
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

std::shared_ptr<const assets::AnimationClip> AnimationSystem::RetargetedClip(
    AnimationHandle handle, SkeletonHandle skeletonHandle, const std::shared_ptr<const RetargetMapAsset>& map)
{
    const assets::AnimationClip* clip = m_registry.animations.Get(handle);
    const assets::SkeletonAsset* target = m_registry.skeletons.Get(skeletonHandle);
    if (!map || !clip || !target)
        return nullptr;
    // The skeleton the clips were made for comes with the map's source model.
    const std::string sourcePath = RetargetSourceSkeletonPath(*map);
    SkeletonHandle sourceHandle = m_registry.FindSkeletonByPath(sourcePath);
    if (!sourceHandle.IsValid() && !sourcePath.empty() && m_importClip && !m_failedImports.contains(sourcePath))
    {
        m_importClip(sourcePath);
        sourceHandle = m_registry.FindSkeletonByPath(sourcePath);
        if (!sourceHandle.IsValid())
        {
            m_failedImports[sourcePath] = true;
            Debug::LogWarning("AnimationSystem: retarget source '%s' has no skeleton", map->source.c_str());
        }
    }
    const assets::SkeletonAsset* source = m_registry.skeletons.Get(sourceHandle);
    if (!source || source == target || !ClipNeedsRetarget(*clip, *source, *target))
        return nullptr;

    const auto current = [&](const ConvertedClip& entry) {
        return entry.channelData == clip->channels.data() && entry.channelCount == clip->channels.size() &&
               entry.duration == clip->duration && entry.looping == clip->looping && entry.rootMotion == clip->rootMotion &&
               entry.events == clip->events;
    };
    for (const ConvertedClip& entry : m_convertedClips)
        if (entry.clip == handle && entry.skeleton == skeletonHandle && entry.map == map && current(entry))
            return entry.result;
    // Conversions nobody plays any more and that a changed map or clip replaced.
    std::erase_if(m_convertedClips, [&](const ConvertedClip& entry) {
        return entry.result.use_count() == 1 &&
               (entry.map != map || (entry.clip == handle && entry.skeleton == skeletonHandle));
    });
    ConvertedClip entry;
    entry.clip = handle;
    entry.skeleton = skeletonHandle;
    entry.map = map;
    entry.channelData = clip->channels.data();
    entry.channelCount = clip->channels.size();
    entry.duration = clip->duration;
    entry.looping = clip->looping;
    entry.rootMotion = clip->rootMotion;
    entry.events = clip->events;
    entry.result = std::make_shared<const assets::AnimationClip>(RetargetClip(*clip, *source, *target, *map));
    m_convertedClips.push_back(entry);
    return entry.result;
}

namespace {

using ClipList = std::vector<std::shared_ptr<const assets::AnimationClip>>;

// The clip of a clip source: the one converted for the figure, else the controller's own.
const assets::AnimationClip* ClipOfSource(const assets::AssetRegistry& registry, AnimationHandle handle, const ClipList& converted,
                                          size_t source)
{
    if (source < converted.size() && converted[source])
        return converted[source].get();
    return registry.animations.Get(handle);
}

// Skeleton mode: the bone of each channel of every clip source of a machine (its
// states, then its blend samples). A channel goes to the bone of its name, so a
// clip from another file of the same rig fits whatever order that file lists
// the bones in; a name the skeleton does not have keeps the clip's own index.
void BuildBoneSlots(const CompiledAnimationController& machine, const assets::SkeletonAsset& skeleton,
                    const assets::AssetRegistry& registry, const ClipList& converted, std::vector<std::vector<int32_t>>& out)
{
    const size_t stateCount = machine.states.size();
    out.assign(stateCount + machine.blendSamples.size(), {});
    for (size_t s = 0; s < out.size(); ++s)
    {
        const auto* clip = ClipOfSource(
            registry, s < stateCount ? machine.states[s].clip : machine.blendSamples[s - stateCount].clip, converted, s);
        if (!clip)
            continue;
        out[s].reserve(clip->channels.size());
        for (const assets::AnimationChannel& ch : clip->channels)
        {
            int32_t slot = ch.targetIndex;
            if (!ch.targetName.empty())
                for (size_t b = 0; b < skeleton.bones.size(); ++b)
                    if (skeleton.bones[b].name == ch.targetName)
                    {
                        slot = static_cast<int32_t>(b);
                        break;
                    }
            out[s].push_back(slot);
        }
    }
}

// 1 for the named bones and every bone below them, 0 elsewhere; no names: all 1.
std::vector<float> LayerBoneMask(const assets::SkeletonAsset* skeleton, const std::vector<std::string>& maskBones)
{
    if (!skeleton)
        return {};
    const size_t count = skeleton->bones.size();
    std::vector<float> mask(count, maskBones.empty() ? 1.f : 0.f);
    if (maskBones.empty())
        return mask;
    // Bones come parent first in most files, but do not rely on it: walk up.
    for (size_t b = 0; b < count; ++b)
        for (int32_t i = static_cast<int32_t>(b), guard = 0; i >= 0 && static_cast<size_t>(i) < count && guard <= static_cast<int32_t>(count);
             i = skeleton->bones[static_cast<size_t>(i)].parentIndex, ++guard)
            if (std::find(maskBones.begin(), maskBones.end(), skeleton->bones[static_cast<size_t>(i)].name) != maskBones.end())
            {
                mask[b] = 1.f;
                break;
            }
    return mask;
}

// The object of each bone below the animator: the entity that carries the bone's
// name (imported models bring one per joint). NULL_ENTITY where there is none.
// The animator itself only counts when nothing below it has the name (a model
// root can share its filename-derived name with a bone).
std::vector<EntityID> FindBoneObjects(const ecs::World& world, EntityID animator, const assets::SkeletonAsset& skeleton)
{
    std::vector<EntityID> nodes(skeleton.bones.size(), NULL_ENTITY);
    std::unordered_map<std::string_view, size_t> boneByName;
    boneByName.reserve(skeleton.bones.size());
    for (size_t b = 0; b < skeleton.bones.size(); ++b)
        if (!skeleton.bones[b].name.empty())
            boneByName.emplace(skeleton.bones[b].name, b);
    if (boneByName.empty())
        return nodes;
    world.View<NameComponent>([&](EntityID id, const NameComponent& name) {
        const auto it = boneByName.find(std::string_view(name.name));
        if (it == boneByName.end() || !IsSelfOrDescendant(world, id, animator))
            return;
        EntityID& slot = nodes[it->second];
        if (!slot.IsValid() || slot == animator)
            slot = id;
    });
    return nodes;
}

// Writes the local pose of the bones into their objects. Untouched while the
// pose stands still, so a paused figure dirties no transform.
void PoseBoneObjects(ecs::World& world, const std::vector<EntityID>& boneNodes, const std::vector<BonePose>& pose)
{
    const auto same = [](const math::Vec3& a, const math::Vec3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; };
    for (size_t i = 0; i < boneNodes.size() && i < pose.size(); ++i)
    {
        const EntityID id = boneNodes[i];
        if (!id.IsValid() || !world.IsAlive(id))
            continue;
        auto* tf = world.Get<TransformComponent>(id);
        if (!tf)
            continue;
        const BonePose& p = pose[i];
        if (same(tf->localPosition, p.position) && same(tf->localScale, p.scale) &&
            tf->localRotation.x == p.rotation.x && tf->localRotation.y == p.rotation.y &&
            tf->localRotation.z == p.rotation.z && tf->localRotation.w == p.rotation.w)
            continue;
        tf->localPosition = p.position;
        tf->localRotation = p.rotation;
        tf->localScale    = p.scale;
        tf->dirty         = true;
        ++tf->localVersion;
    }
}

} // namespace

bool AnimationSystem::EnsureControllerBound(ecs::World& world, EntityID entity, AnimationPlayerComponent& player)
{
    AnimationControllerRuntime& rt = player.controllerState;
    if (!player.HasController())
        return false;
    const auto controller = m_controllers.Get(player.controllerAssetPath);
    if (!controller)
        return false;
    const std::shared_ptr<const RetargetMapAsset> retargetMap =
        player.retargetMap.empty() ? nullptr : m_retargetMaps.Get(player.retargetMap);

    // (Re)bind: sizes every buffer once; the frame below allocates nothing.
    if (!rt.bound || rt.controller != controller || rt.boundPath != player.controllerAssetPath || rt.retargetMap != retargetMap)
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
        rt.boneNodes.clear();
        rt.retargetMap = retargetMap;
        rt.retargetClips.clear();
        // Clips made for the retarget map's skeleton, converted for the figure's.
        const auto convertClips = [&](const CompiledAnimationController& machine, SkeletonHandle skeleton, ClipList& out) {
            out.clear();
            if (!retargetMap)
                return;
            const size_t stateCount = machine.states.size();
            out.resize(stateCount + machine.blendSamples.size());
            for (size_t s = 0; s < out.size(); ++s)
                out[s] = RetargetedClip(s < stateCount ? machine.states[s].clip : machine.blendSamples[s - stateCount].clip,
                                        skeleton, retargetMap);
        };
        size_t slotCount = 0;
        if (rt.skinEntity.IsValid())
        {
            const SkeletonHandle skeletonHandle = world.Get<SkinComponent>(rt.skinEntity)->skeleton;
            const auto* skeleton = m_registry.skeletons.Get(skeletonHandle);
            slotCount = skeleton ? skeleton->bones.size() : 0u;
            // Bones a clip does not animate keep the model's rest pose.
            rt.rest = skeleton ? engine::animation::SkeletonPoseEvaluator::RestPose(*skeleton) : std::vector<BonePose>{};
            if (skeleton)
            {
                rt.boneNodes = FindBoneObjects(world, entity, *skeleton);
                convertClips(*controller, skeletonHandle, rt.retargetClips);
                BuildBoneSlots(*controller, *skeleton, m_registry, rt.retargetClips, rt.stateSlots);
            }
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
                if (const auto* tf = rt.nodes[i].IsValid() ? std::as_const(world).Get<TransformComponent>(rt.nodes[i]) : nullptr)
                    rt.rest[i] = {tf->localPosition, tf->localRotation, tf->localScale};
        }
        rt.current.assign(slotCount, BonePose{});
        rt.previous.assign(slotCount, BonePose{});
        rt.frozen.assign(slotCount, BonePose{});
        rt.blendScratch.assign(slotCount, BonePose{});
        rt.output = rt.rest;

        // Layers (skeletons only): their own state machines, their bone masks.
        rt.layers.clear();
        if (rt.skinEntity.IsValid())
        {
            const SkeletonHandle skeletonHandle = world.Get<SkinComponent>(rt.skinEntity)->skeleton;
            const auto* skeleton = m_registry.skeletons.Get(skeletonHandle);
            rt.layers.resize(controller->layers.size());
            for (size_t l = 0; l < controller->layers.size(); ++l)
            {
                const auto& layer = controller->layers[l];
                AnimationLayerRuntime& lr = rt.layers[l];
                ResetAnimationController(*layer.machine, lr.instance);
                lr.mask = LayerBoneMask(skeleton, layer.maskBones);
                lr.weight = layer.weight;
                lr.clipSlots.clear();
                lr.retargetClips.clear();
                if (skeleton)
                {
                    convertClips(*layer.machine, skeletonHandle, lr.retargetClips);
                    BuildBoneSlots(*layer.machine, *skeleton, m_registry, lr.retargetClips, lr.clipSlots);
                }
                lr.reference.clear();
                lr.noChange.clear();
                lr.referenceValid = false;
                if (layer.blend == AnimationLayerBlend::Additive)
                {
                    lr.reference.assign(layer.machine->states.size() + layer.machine->blendSamples.size(),
                                        std::vector<BonePose>(slotCount));
                    lr.noChange.assign(slotCount, BonePose{});
                }
                lr.current.assign(slotCount, BonePose{});
                lr.previous.assign(slotCount, BonePose{});
                lr.frozen.assign(slotCount, BonePose{});
                lr.output.assign(slotCount, BonePose{});
            }
        }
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
    // (The step itself tells how far it moved: in a sync group that is not the
    // state's own pace.)
    const float timeAfter = !fired && in.current == stateBefore ? in.currentTime : timeBefore + in.steppedCurrent;
    const float previousTimeAfter = previousTimeBefore + in.steppedPrevious;
    // Events of the state that played during this step (up to a transition); a
    // blend space fires those of its clip with the highest weight.
    const auto fireEvents = [&](const CompiledAnimationController& m, const AnimationControllerInstance& inst,
                                const ClipList& converted, int32_t stateBefore, float timeBefore, float timeAfter) {
        if (stateBefore < 0 || static_cast<size_t>(stateBefore) >= m.states.size())
            return;
        const auto& state = m.states[static_cast<size_t>(stateBefore)];
        const auto fire = [&](const assets::AnimationEvent& event) { m_fired.push_back({entity, &event}); };
        if (IsBlendSpaceKind(state.kind))
        {
            const int32_t sample = BlendSpaceWeightsOf(m, stateBefore, inst).Dominant();
            if (sample >= 0)
            {
                const auto& blend = m.blendSamples[static_cast<size_t>(sample)];
                if (const auto* clip = ClipOfSource(m_registry, blend.clip, converted, m.states.size() + static_cast<size_t>(sample)))
                    ForEachPassedEvent(*clip, blend.duration, state.looping,
                                       BlendSampleTime(m, stateBefore, sample, timeBefore, true),
                                       BlendSampleTime(m, stateBefore, sample, timeAfter, true), fire);
            }
        }
        else if (const auto* clip = ClipOfSource(m_registry, state.clip, converted, static_cast<size_t>(stateBefore)))
            ForEachPassedEvent(*clip, state.duration, state.looping, timeBefore, timeAfter, fire);
    };
    fireEvents(c, in, rt.retargetClips, stateBefore, timeBefore, timeAfter);

    // Layers step after the base on the same parameters; a trigger one of them
    // used is cleared for all.
    for (size_t l = 0; l < rt.layers.size() && l < c.layers.size(); ++l)
    {
        const CompiledAnimationController& m = *c.layers[l].machine;
        AnimationLayerRuntime& lr = rt.layers[l];
        AnimationControllerInstance& li = lr.instance;
        for (size_t p = 0; p < li.parameters.size() && p < in.parameters.size(); ++p)
            li.parameters[p] = in.parameters[p];
        const bool layerWasBlending = li.Blending();
        const int32_t layerStateBefore = li.current;
        const float layerTimeBefore = li.currentTime;
        const bool layerFired = StepAnimationController(m, li, dt * player.speed);
        const float layerTimeAfter = !layerFired && li.current == layerStateBefore ? li.currentTime
                                                                                   : layerTimeBefore + li.steppedCurrent;
        fireEvents(m, li, lr.retargetClips, layerStateBefore, layerTimeBefore, layerTimeAfter);
        for (size_t p = 0; p < li.parameters.size() && p < in.parameters.size(); ++p)
            if (c.parameters[p].type == AnimationParameterType::Trigger && li.parameters[p] == 0.f)
                in.parameters[p] = 0.f;
        if (layerFired && li.previousFrozen && layerWasBlending)
            lr.frozen = lr.output;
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
        if (const auto* skin = std::as_const(world).Get<SkinComponent>(rt.skinEntity))
        {
            skeleton = m_registry.skeletons.Get(skin->skeleton);
            if (skeleton)
            {
                SkinToAnimator(world, rt.skinEntity, entity, skinToAnimator, skinToAnimatorRotation);
                animatorUp = AnimatorUp(world, entity);
            }
        }
    const auto rootMotionOf = [&](const assets::AnimationClip* clip, RootMotionSetup& setup) -> const assets::AnimationClip* {
        if (!skeleton)
            return nullptr;
        return clip && PrepareRootMotion(*clip, *skeleton, skinToAnimator, skinToAnimatorRotation, animatorUp, setup) ? clip : nullptr;
    };
    // Motion of one clip over [from, to] (unwrapped clip time); false without root motion.
    // (Base machine only: `source` is its clip source, see stateSlots.)
    const auto clipMotion = [&](AnimationHandle handle, size_t source, float duration, bool looping, float from, float to,
                                engine::animation::RootMotionDelta& out) {
        RootMotionSetup setup;
        const assets::AnimationClip* clip = rootMotionOf(ClipOfSource(m_registry, handle, rt.retargetClips, source), setup);
        if (!clip)
            return false;
        out = engine::animation::ComputeRootMotion(*clip, setup.bone, setup.space, duration, looping, from, to);
        return true;
    };
    // Motion of one state over [from, to] (unwrapped state time); a blend space
    // mixes the motion of its clips (two, or three in 2D) by weight.
    const auto stateMotion = [&](int32_t state, float from, float to, engine::animation::RootMotionDelta& out) {
        const auto& st = c.states[static_cast<size_t>(state)];
        if (!IsBlendSpaceKind(st.kind))
            return clipMotion(st.clip, static_cast<size_t>(state), st.duration, st.looping, from, to, out);
        const BlendSpaceWeights weights = BlendSpaceWeightsOf(c, state, in);
        if (weights.a < 0)
            return false;
        const auto sampleMotion = [&](int32_t sample, engine::animation::RootMotionDelta& motion) {
            const auto& blend = c.blendSamples[static_cast<size_t>(sample)];
            return clipMotion(blend.clip, c.states.size() + static_cast<size_t>(sample), blend.duration, st.looping, BlendSampleTime(c, state, sample, from, true),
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
        if (weights.c < 0)
        {
            out = engine::animation::BlendRootMotion(a, b, weights.weightB);
            return hasA || hasB;
        }
        // Three clips: a and b by their share of each other, then c on top.
        engine::animation::RootMotionDelta ab, third;
        const float pair = 1.f - weights.weightC;
        ab = engine::animation::BlendRootMotion(a, b, pair > 0.f ? weights.weightB / pair : 0.f);
        const bool hasC = sampleMotion(weights.c, third);
        out = engine::animation::BlendRootMotion(ab, third, weights.weightC);
        return hasA || hasB || hasC;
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
            hasPrevious = stateMotion(previousBefore, previousTimeBefore, previousTimeAfter, previousMotion);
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

    // One clip source (state or blend sample, see stateSlots) into a pose. With
    // `references` (additive layers) the result is the change against the
    // source's reference pose instead.
    // `slots` holds per source the pose slot of each channel (see stateSlots).
    using PoseList = std::vector<std::vector<BonePose>>;
    using SlotList = std::vector<std::vector<int32_t>>;
    // `converted` holds per source the clip converted for this figure (see retargetClips).
    const auto sampleClip = [&](AnimationHandle handle, size_t source, float clipTime, std::vector<BonePose>& pose,
                                const SlotList& slots, const ClipList& converted, const PoseList* references) {
        pose = rt.rest; // same size: copies, no allocation
        if (const auto* clip = ClipOfSource(m_registry, handle, converted, source))
        {
            SampleClipInto(*clip, clipTime, source < slots.size() ? &slots[source] : nullptr, pose);
            RootMotionSetup setup;
            if (player.applyRootMotion && rootMotionOf(clip, setup) && static_cast<size_t>(setup.bone) < pose.size())
                engine::animation::RemoveRootMotion(*clip, setup.bone, setup.space, pose[static_cast<size_t>(setup.bone)]);
        }
        if (references && source < references->size() && (*references)[source].size() == pose.size())
            for (size_t i = 0; i < pose.size(); ++i)
                pose[i] = PoseChange((*references)[source][i], pose[i]);
    };
    // A state of machine m into a pose; an empty clip state (layers) shows `below`.
    const auto sampleState = [&](const CompiledAnimationController& m, const AnimationControllerInstance& inst, size_t sourceBase,
                                 int32_t state, float time, std::vector<BonePose>& pose, const std::vector<BonePose>& below,
                                 const SlotList& slots, const ClipList& converted, const PoseList* references) {
        if (state < 0)
        {
            pose = below;
            return;
        }
        const auto& st = m.states[static_cast<size_t>(state)];
        if (!IsBlendSpaceKind(st.kind))
        {
            if (st.empty)
                pose = below; // the base's `below` is the rest pose
            else
                sampleClip(st.clip, sourceBase + static_cast<size_t>(state), StateSampleTime(m, state, time), pose, slots, converted,
                           references);
            return;
        }
        const BlendSpaceWeights weights = BlendSpaceWeightsOf(m, state, inst);
        if (weights.a < 0)
        {
            pose = below;
            return;
        }
        const auto sample = [&](int32_t index, std::vector<BonePose>& into) {
            sampleClip(m.blendSamples[static_cast<size_t>(index)].clip, sourceBase + m.states.size() + static_cast<size_t>(index),
                       BlendSampleTime(m, state, index, time), into, slots, converted, references);
        };
        sample(weights.a, pose);
        if (weights.b == weights.a || weights.weightB <= 0.f)
            return;
        // Two clips by weightB; a third (2D) is laid over that mix by its weight.
        const float pair = 1.f - (weights.c >= 0 ? weights.weightC : 0.f);
        sample(weights.b, rt.blendScratch);
        for (size_t i = 0; i < pose.size(); ++i)
            pose[i] = MixPose(pose[i], rt.blendScratch[i], pair > 0.f ? weights.weightB / pair : 0.f);
        if (weights.c < 0 || weights.weightC <= 0.f)
            return;
        sample(weights.c, rt.blendScratch);
        for (size_t i = 0; i < pose.size(); ++i)
            pose[i] = MixPose(pose[i], rt.blendScratch[i], weights.weightC);
    };
    // The pose of a machine: its current state, cross-faded from the previous one.
    const auto poseMachine = [&](const CompiledAnimationController& m, const AnimationControllerInstance& inst, size_t sourceBase,
                                 std::vector<BonePose>& current, std::vector<BonePose>& previous,
                                 const std::vector<BonePose>& frozen, const std::vector<BonePose>& below,
                                 std::vector<BonePose>& output, const SlotList& slots, const ClipList& converted,
                                 const PoseList* references) {
        sampleState(m, inst, sourceBase, inst.current, inst.currentTime, current, below, slots, converted, references);
        if (inst.Blending())
        {
            const std::vector<BonePose>* from = &frozen;
            if (!inst.previousFrozen)
            {
                sampleState(m, inst, sourceBase, inst.previous, inst.previousTime, previous, below, slots, converted, references);
                from = &previous;
            }
            const float weight = inst.CurrentWeight();
            for (size_t i = 0; i < output.size(); ++i)
                output[i] = MixPose((*from)[i], current[i], weight);
        }
        else
        {
            output = current;
        }
    };
    poseMachine(c, in, 0u, rt.current, rt.previous, rt.frozen, rt.rest, rt.output, rt.stateSlots, rt.retargetClips, nullptr);

    // Layers, lowest first: each replaces its masked bones by its own pose, by its
    // weight; an additive layer adds what its clips change instead.
    for (size_t l = 0; l < rt.layers.size() && l < c.layers.size(); ++l)
    {
        const auto& layer = c.layers[l];
        AnimationLayerRuntime& lr = rt.layers[l];
        if (lr.output.size() != rt.output.size() || lr.mask.size() != rt.output.size())
            continue;
        const AnimationControllerInstance& li = lr.instance;
        const auto isEmpty = [&](int32_t state) {
            return state < 0 || layer.machine->states[static_cast<size_t>(state)].empty;
        };
        if (isEmpty(li.current) && (!li.Blending() || (!li.previousFrozen && isEmpty(li.previous))))
            continue; // nothing of its own to show
        if (layer.blend == AnimationLayerBlend::Additive)
        {
            const auto& m = *layer.machine;
            if (lr.noChange.size() != rt.output.size() || lr.reference.size() != m.states.size() + m.blendSamples.size())
                continue;
            // The first frame of every clip of the layer, as the clips are sampled now.
            if (!lr.referenceValid || lr.referenceRootMotion != player.applyRootMotion)
            {
                for (size_t s = 0; s < lr.reference.size(); ++s)
                    sampleClip(s < m.states.size() ? m.states[s].clip : m.blendSamples[s - m.states.size()].clip, s, 0.f,
                               lr.reference[s], lr.clipSlots, lr.retargetClips, nullptr);
                lr.referenceValid = true;
                lr.referenceRootMotion = player.applyRootMotion;
            }
            poseMachine(m, lr.instance, 0u, lr.current, lr.previous, lr.frozen, lr.noChange, lr.output, lr.clipSlots, lr.retargetClips,
                        &lr.reference);
            for (size_t i = 0; i < rt.output.size(); ++i)
                if (const float w = lr.weight * lr.mask[i]; w > 0.f)
                    rt.output[i] = AddPoseChange(rt.output[i], lr.output[i], w);
            continue;
        }
        poseMachine(*layer.machine, lr.instance, 0u, lr.current, lr.previous, lr.frozen, rt.output, lr.output, lr.clipSlots, lr.retargetClips,
                    nullptr);
        for (size_t i = 0; i < rt.output.size(); ++i)
            if (const float w = lr.weight * lr.mask[i]; w > 0.f)
                rt.output[i] = w >= 1.f ? lr.output[i] : MixPose(rt.output[i], lr.output[i], w);
    }

    if (rt.skinEntity.IsValid())
    {
        auto* skin = world.Get<SkinComponent>(rt.skinEntity);
        const auto* skeleton = skin ? m_registry.skeletons.Get(skin->skeleton) : nullptr;
        if (skeleton)
        {
            engine::animation::SkeletonPoseEvaluator::EvaluateInto(*skeleton, rt.output, rt.worldScratch, skin->bonePalette);
            ShareSkinPose(world, entity, rt.skinEntity);
            // The bone objects of the model follow, and with them what is attached to them.
            PoseBoneObjects(world, rt.boneNodes, rt.output);
            rt.correctionShown = false;
        }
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
            // Retargeting: a clip made for the map's skeleton plays converted for this figure's.
            if (!player.retargetMap.empty() || player.retargetedClip)
            {
                const auto map = player.retargetMap.empty() ? nullptr : m_retargetMaps.Get(player.retargetMap);
                if (map != player.retargetedWith || player.clip != player.retargetedFrom)
                {
                    const EntityID skinned = map ? FindDrivenSkin(world, entity, m_registry) : NULL_ENTITY;
                    const auto* skin = skinned.IsValid() ? std::as_const(world).Get<SkinComponent>(skinned) : nullptr;
                    player.retargetedClip = skin ? RetargetedClip(player.clip, skin->skeleton, map) : nullptr;
                    player.retargetedWith = map;
                    player.retargetedFrom = player.clip;
                    player.bindingsDirty = true;
                }
                if (player.retargetedClip)
                    clip = player.retargetedClip.get();
            }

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

            // --- Skeleton path: the animator's skin, else the skins of the model below it ---
            const EntityID skinEntity = FindDrivenSkin(world, entity, m_registry);
            if (auto* skin = skinEntity.IsValid() ? world.Get<SkinComponent>(skinEntity) : nullptr)
            {
                const assets::SkeletonAsset* skeleton =
                    m_registry.skeletons.Get(skin->skeleton);
                if (skeleton)
                {
                    math::Mat4 skinToAnimator = math::Mat4::Identity();
                    math::Quat skinToAnimatorRotation = math::Quat::Identity();
                    SkinToAnimator(world, skinEntity, entity, skinToAnimator, skinToAnimatorRotation);
                    RootMotionSetup setup;
                    const bool rootMotion = clip->rootMotion.enabled &&
                                            PrepareRootMotion(*clip, *skeleton, skinToAnimator, skinToAnimatorRotation,
                                                              AnimatorUp(world, entity), setup);
                    StoreRootMotion(player,
                                    rootMotion ? engine::animation::ComputeRootMotion(*clip, setup.bone, setup.space, clip->duration,
                                                                                      player.looping, timeBefore, unwrappedTime)
                                               : engine::animation::RootMotionDelta{},
                                    rootMotion);
                    UpdateSkeletalAnimation(*skin, *clip, *skeleton, sampleTime, setup.bone,
                                            rootMotion && player.applyRootMotion ? &setup.space : nullptr);
                    ShareSkinPose(world, entity, skinEntity);
                    // An animator above the skins also moves the objects of its
                    // hierarchy the clip names (bone objects, attached parts).
                    if (skinEntity != entity)
                        UpdateNodeAnimation(world, player, *clip, sampleTime);
                    return;
                }
            }
            StoreRootMotion(player, {}, false);

            // --- Node-Pfad: reine TransformComponent-Schreibweise ---
            UpdateNodeAnimation(world, player, *clip, sampleTime);
        });
}

// =============================================================================
// Pose corrections (aim constraints, two-bone IK)
// =============================================================================

EntityID FindAimAnimator(const ecs::World& world, EntityID entity)
{
    for (uint32_t depth = 0u; entity.IsValid() && world.IsAlive(entity) && depth < 1024u; ++depth)
    {
        if (const auto* player = std::as_const(world).Get<AnimationPlayerComponent>(entity); player && player->HasController())
            return entity;
        const auto* parent = std::as_const(world).Get<ParentComponent>(entity);
        entity = parent ? parent->parent : NULL_ENTITY;
    }
    return NULL_ENTITY;
}

std::vector<std::string> ListAimChainBones(const ecs::World& world, const assets::AssetRegistry& registry, EntityID entity)
{
    std::vector<std::string> names;
    const EntityID animator = FindAimAnimator(world, entity);
    const EntityID skinEntity = animator.IsValid() ? FindDrivenSkin(world, animator, registry) : NULL_ENTITY;
    const auto* skin = skinEntity.IsValid() ? std::as_const(world).Get<SkinComponent>(skinEntity) : nullptr;
    const auto* skeleton = skin ? registry.skeletons.Get(skin->skeleton) : nullptr;
    if (!skeleton)
        return names;
    const std::vector<EntityID> boneNodes = FindBoneObjects(world, animator, *skeleton);
    // The first bone object on the way up, then its parents in the skeleton.
    for (uint32_t depth = 0u; entity.IsValid() && depth < 1024u; ++depth)
    {
        const auto it = std::find(boneNodes.begin(), boneNodes.end(), entity);
        if (it != boneNodes.end())
        {
            for (int32_t b = static_cast<int32_t>(it - boneNodes.begin()), guard = 0;
                 b >= 0 && static_cast<size_t>(b) < skeleton->bones.size() && guard <= static_cast<int32_t>(skeleton->bones.size());
                 b = skeleton->bones[static_cast<size_t>(b)].parentIndex, ++guard)
                names.push_back(skeleton->bones[static_cast<size_t>(b)].name);
            break;
        }
        if (entity == animator)
            break;
        const auto* parent = std::as_const(world).Get<ParentComponent>(entity);
        entity = parent ? parent->parent : NULL_ENTITY;
    }
    return names;
}

namespace {

// Skin palette and bone objects of a controller figure show `pose`.
void ShowControllerPose(ecs::World& world, EntityID animator, AnimationControllerRuntime& rt,
                        const assets::AssetRegistry& registry, const std::vector<BonePose>& pose)
{
    auto* skin = rt.skinEntity.IsValid() ? world.Get<SkinComponent>(rt.skinEntity) : nullptr;
    const auto* skeleton = skin ? registry.skeletons.Get(skin->skeleton) : nullptr;
    if (!skeleton)
        return;
    engine::animation::SkeletonPoseEvaluator::EvaluateInto(*skeleton, pose, rt.worldScratch, skin->bonePalette);
    ShareSkinPose(world, animator, rt.skinEntity);
    PoseBoneObjects(world, rt.boneNodes, pose);
}

// The object a saved GUID refers to, kept in `cache` (which a script may also
// have set directly); NULL_ENTITY without one.
EntityID ResolveGuidObject(ecs::World& world, const std::string& guid, EntityID& cache, uint32_t& retry)
{
    if (cache.IsValid() && world.IsAlive(cache))
        return cache;
    cache = NULL_ENTITY;
    if (guid.empty())
        return NULL_ENTITY;
    if (retry > 0)
    {
        --retry;
        return NULL_ENTITY;
    }
    world.View<GuidComponent>([&](EntityID id, const GuidComponent& component) {
        if (!cache.IsValid() && component.guid == guid)
            cache = id;
    });
    if (!cache.IsValid())
        retry = 30;   // an object that does not exist (yet): look again now and then
    return cache;
}

// The world point an aim constraint points at; false without a target.
bool AimTargetWorld(ecs::World& world, AimConstraintComponent& aim, math::Vec3& out)
{
    if (aim.hasTargetPoint)
    {
        out = aim.targetPoint;
        return true;
    }
    if (!ResolveGuidObject(world, aim.targetGuid, aim.targetEntity, aim.targetRetry).IsValid())
        return false;
    out = WorldFromLocalTransforms(world, aim.targetEntity).TransformPoint(math::Vec3::Zero());
    return true;
}

} // namespace

void AnimationSystem::ApplyPoseCorrections(ecs::World& world, float dt, const IFootGroundQuery* ground)
{
    // The corrections of this frame and the figure each belongs to.
    m_corrections.clear();
    // The figure a correction on `entity` belongs to and the bone the object hangs
    // on: its own, or the first bone object above it. False without a playing figure.
    const auto locate = [&](EntityID entity, EntityID& animator, int32_t& tipBone) {
        if (!IsEntityActiveInHierarchy(world, entity))
            return false;
        animator = FindAimAnimator(world, entity);
        const auto* player = animator.IsValid() ? std::as_const(world).Get<AnimationPlayerComponent>(animator) : nullptr;
        if (!player || !IsEntityActiveInHierarchy(world, animator))
            return false;
        const AnimationControllerRuntime& rt = player->controllerState;
        if (!rt.bound || !rt.skinEntity.IsValid() || rt.output.empty())
            return false;
        tipBone = -1;
        EntityID current = entity;
        for (uint32_t depth = 0u; current.IsValid() && depth < 1024u; ++depth)
        {
            const auto it = std::find(rt.boneNodes.begin(), rt.boneNodes.end(), current);
            if (it != rt.boneNodes.end())
            {
                tipBone = static_cast<int32_t>(it - rt.boneNodes.begin());
                break;
            }
            if (current == animator)
                break;
            const auto* parent = std::as_const(world).Get<ParentComponent>(current);
            current = parent ? parent->parent : NULL_ENTITY;
        }
        return tipBone >= 0;
    };
    world.View<AimConstraintComponent>([&](EntityID entity, AimConstraintComponent& aim) {
        aim.solved = false;
        EntityID animator = NULL_ENTITY;
        int32_t tipBone = -1;
        if (!locate(entity, animator, tipBone))
        {
            aim.hasSmoothed = false;
            return;
        }
        m_corrections.push_back({animator, entity, tipBone});
    });
    // Foot placement sits on the figure and names its bones itself.
    world.View<FootPlacementComponent>([&](EntityID entity, FootPlacementComponent& placement) {
        placement.solved = false;
        PoseCorrection correction;
        correction.entity = entity;
        correction.kind = PoseCorrection::Kind::FootPlacement;
        correction.animator = ground && IsEntityActiveInHierarchy(world, entity) ? FindAimAnimator(world, entity) : NULL_ENTITY;
        const auto* player = correction.animator.IsValid() ? std::as_const(world).Get<AnimationPlayerComponent>(correction.animator) : nullptr;
        if (!player || !IsEntityActiveInHierarchy(world, correction.animator) || !player->controllerState.bound ||
            !player->controllerState.skinEntity.IsValid() || player->controllerState.output.empty())
        {
            placement.ResetRuntime();
            return;
        }
        m_corrections.push_back(correction);
    });
    world.View<TwoBoneIkComponent>([&](EntityID entity, TwoBoneIkComponent& ik) {
        ik.solved = false;
        ik.reached = false;
        PoseCorrection correction;
        correction.entity = entity;
        correction.kind = PoseCorrection::Kind::Ik;
        if (!locate(entity, correction.animator, correction.tipBone))
            return;
        const auto* skin = std::as_const(world).Get<SkinComponent>(world.Get<AnimationPlayerComponent>(correction.animator)->controllerState.skinEntity);
        const auto* skeleton = skin ? m_registry.skeletons.Get(skin->skeleton) : nullptr;
        if (!skeleton || !ResolveTwoBoneIkChain(*skeleton, correction.tipBone, ik.midBone, ik.rootBone,
                                                correction.midBone, correction.rootBone))
            return;
        m_corrections.push_back(correction);
    });

    // Figures that showed a correction and have none now go back to the animated
    // pose (a playing figure already did in Update).
    world.View<AnimationPlayerComponent>([&](EntityID entity, AnimationPlayerComponent& player) {
        AnimationControllerRuntime& rt = player.controllerState;
        if (!rt.correctionShown || !rt.bound)
            return;
        for (const PoseCorrection& correction : m_corrections)
            if (correction.animator == entity)
                return;
        rt.correctionShown = false;
        ShowControllerPose(world, entity, rt, m_registry, rt.output);
    });
    if (m_corrections.empty())
        return;

    // Per figure the aim constraints first, then foot placement, then the IK chains;
    // in each kind bones nearer the root first: a correction further down sees what
    // the ones above it did.
    std::sort(m_corrections.begin(), m_corrections.end(), [](const PoseCorrection& a, const PoseCorrection& b) {
        if (a.animator != b.animator) return a.animator.value < b.animator.value;
        if (a.kind != b.kind) return a.kind < b.kind;
        const int32_t boneA = a.kind == PoseCorrection::Kind::Ik ? a.rootBone : a.tipBone;
        const int32_t boneB = b.kind == PoseCorrection::Kind::Ik ? b.rootBone : b.tipBone;
        if (boneA != boneB) return boneA < boneB;
        return a.entity.value < b.entity.value;
    });

    for (size_t first = 0; first < m_corrections.size();)
    {
        const EntityID animator = m_corrections[first].animator;
        size_t end = first;
        while (end < m_corrections.size() && m_corrections[end].animator == animator)
            ++end;
        auto* player = world.Get<AnimationPlayerComponent>(animator);
        AnimationControllerRuntime& rt = player->controllerState;
        const auto* skin = std::as_const(world).Get<SkinComponent>(rt.skinEntity);
        const auto* skeleton = skin ? m_registry.skeletons.Get(skin->skeleton) : nullptr;
        bool any = false;
        if (skeleton && skeleton->bones.size() == rt.output.size())
        {
            rt.corrected = rt.output; // same size after the first frame: copies, no allocation
            const math::Mat4 animatorWorld = WorldFromLocalTransforms(world, animator);

            // The weight of a correction, times its controller parameter if it names one.
            const auto effectiveWeight = [&rt](float weight, const std::string& parameter) {
                weight = std::clamp(weight, 0.f, 1.f);
                if (!parameter.empty())
                    if (const int32_t index = rt.controller->FindParameter(parameter);
                        index >= 0 && static_cast<size_t>(index) < rt.instance.parameters.size())
                        weight *= std::clamp(rt.instance.parameters[static_cast<size_t>(index)], 0.f, 1.f);
                return weight;
            };
            // Skeleton space is the parent of the root bone object (NULL_ENTITY: the
            // world); false when that bone has no object.
            const auto skeletonParentOf = [&](int32_t bone, EntityID& parentOut) {
                int32_t root = bone;
                for (size_t guard = 0; guard < skeleton->bones.size() && skeleton->bones[static_cast<size_t>(root)].parentIndex >= 0; ++guard)
                    root = skeleton->bones[static_cast<size_t>(root)].parentIndex;
                const EntityID rootNode = rt.boneNodes[static_cast<size_t>(root)];
                if (!rootNode.IsValid() || !world.IsAlive(rootNode))
                    return false;
                const auto* rootParent = std::as_const(world).Get<ParentComponent>(rootNode);
                parentOut = rootParent ? rootParent->parent : NULL_ENTITY;
                return true;
            };

            // 1) Aim constraints.
            for (size_t i = first; i < end; ++i)
            {
                const PoseCorrection& correction = m_corrections[i];
                auto* aim = correction.kind == PoseCorrection::Kind::Aim ? world.Get<AimConstraintComponent>(correction.entity) : nullptr;
                if (!aim)
                    continue;

                const float weight = effectiveWeight(aim->weight, aim->weightParameter);

                math::Vec3 targetWorld;
                const bool hasTarget = weight > 0.f && AimTargetWorld(world, *aim, targetWorld);
                // Without a target the chain turns back at the turn speed, then rests.
                const bool release = !hasTarget;
                if (release && (!aim->hasSmoothed || aim->turnSpeed <= 0.f || weight <= 0.f))
                {
                    aim->hasSmoothed = false;
                    continue;
                }

                EntityID skeletonParent = NULL_ENTITY;
                if (!skeletonParentOf(correction.tipBone, skeletonParent))
                    continue;
                const math::Mat4 skeletonWorld = WorldFromLocalTransforms(world, skeletonParent);
                const math::Mat4 worldToSkeleton = skeletonWorld.Inverse();

                AimSolveSettings settings;
                settings.tipBone = correction.tipBone;
                const EntityID tipNode = rt.boneNodes[static_cast<size_t>(correction.tipBone)];
                for (EntityID current = correction.entity; current.IsValid() && current != tipNode;)
                {
                    if (const auto* tf = std::as_const(world).Get<TransformComponent>(current))
                        settings.tipOffset = math::Mat4::TRS(tf->localPosition, tf->localRotation, tf->localScale) * settings.tipOffset;
                    const auto* parent = std::as_const(world).Get<ParentComponent>(current);
                    current = parent ? parent->parent : NULL_ENTITY;
                }
                settings.axis = AimAxisVector(aim->axis);
                settings.target = release ? math::Vec3::Zero() : worldToSkeleton.TransformPoint(targetWorld);
                settings.up = worldToSkeleton.TransformDirection(animatorWorld.TransformDirection({0.f, 1.f, 0.f})).Normalized();
                settings.maxYawDeg = aim->maxYaw;
                settings.maxPitchDeg = aim->maxPitch;
                settings.weight = weight;
                settings.maxStepDeg = aim->turnSpeed > 0.f ? aim->turnSpeed * std::max(dt, 0.f) : -1.f;
                settings.release = release;

                m_aimChain.clear();
                for (const AimConstraintComponent::Bone& bone : aim->bones)
                    for (size_t b = 0; b < skeleton->bones.size(); ++b)
                        if (skeleton->bones[b].name == bone.name)
                        {
                            m_aimChain.push_back({static_cast<int32_t>(b), bone.weight});
                            break;
                        }

                const AimSolveResult result = SolveAim(*skeleton, rt.corrected, settings, m_aimChain,
                                                       aim->smoothedDirection, aim->hasSmoothed, m_aimScratch);
                if (!result.solved)
                    continue;
                any = true;
                if (result.atRest)
                    aim->hasSmoothed = false;
                aim->solved = !release;
                aim->residualDegrees = result.residualDegrees;
                aim->animatedDirectionWorld = skeletonWorld.TransformDirection(result.animatedDirection).Normalized();
                aim->targetWorld = targetWorld;
            }

            // 2) Foot placement: pelvis, then the legs. Hand IK below sees the moved pelvis.
            for (size_t i = first; i < end && ground; ++i)
            {
                const PoseCorrection& correction = m_corrections[i];
                auto* placement = correction.kind == PoseCorrection::Kind::FootPlacement
                                      ? world.Get<FootPlacementComponent>(correction.entity) : nullptr;
                if (!placement)
                    continue;
                int32_t pelvisBone = -1;
                for (size_t b = 0; b < skeleton->bones.size(); ++b)
                    if (skeleton->bones[b].name == placement->pelvisBone)
                    {
                        pelvisBone = static_cast<int32_t>(b);
                        break;
                    }
                EntityID skeletonParent = NULL_ENTITY;
                if (pelvisBone < 0 || !skeletonParentOf(pelvisBone, skeletonParent))
                {
                    placement->ResetRuntime();
                    continue;
                }
                FootPlacementFrame frame;
                frame.figure = animator;
                frame.skeletonWorld = WorldFromLocalTransforms(world, skeletonParent);
                frame.skeletonRotation = WorldRotationFromLocalTransforms(world, skeletonParent);
                frame.figureOrigin = animatorWorld.TransformPoint(math::Vec3::Zero());
                frame.weight = effectiveWeight(placement->weight, placement->weightParameter);
                frame.dt = dt;
                if (SolveFootPlacement(*skeleton, rt.corrected, *placement, frame, *ground, m_ikScratch))
                    any = true;
            }

            // 3) Two-bone IK, upper chains first. It works on what the others left.
            for (size_t i = first; i < end; ++i)
            {
                const PoseCorrection& correction = m_corrections[i];
                auto* ik = correction.kind == PoseCorrection::Kind::Ik ? world.Get<TwoBoneIkComponent>(correction.entity) : nullptr;
                if (!ik)
                    continue;
                const float weight = effectiveWeight(ik->weight, ik->weightParameter);
                if (weight <= 0.f)
                    continue;

                // A point from a script wins over the object and has no rotation.
                EntityID targetEntity = NULL_ENTITY;
                math::Vec3 targetWorld = ik->targetPoint;
                if (!ik->hasTargetPoint)
                {
                    targetEntity = ResolveGuidObject(world, ik->targetGuid, ik->targetEntity, ik->targetRetry);
                    if (!targetEntity.IsValid())
                        continue;
                    targetWorld = WorldFromLocalTransforms(world, targetEntity).TransformPoint(math::Vec3::Zero());
                }

                EntityID skeletonParent = NULL_ENTITY;
                if (!skeletonParentOf(correction.tipBone, skeletonParent))
                    continue;
                const math::Mat4 skeletonWorld = WorldFromLocalTransforms(world, skeletonParent);
                const math::Mat4 worldToSkeleton = skeletonWorld.Inverse();

                TwoBoneIkSettings settings;
                settings.rootBone = correction.rootBone;
                settings.midBone = correction.midBone;
                settings.tipBone = correction.tipBone;
                const EntityID tipNode = rt.boneNodes[static_cast<size_t>(correction.tipBone)];
                for (EntityID current = correction.entity; current.IsValid() && current != tipNode;)
                {
                    if (const auto* tf = std::as_const(world).Get<TransformComponent>(current))
                    {
                        settings.tipOffset = math::Mat4::TRS(tf->localPosition, tf->localRotation, tf->localScale) * settings.tipOffset;
                        settings.tipOffsetRotation = (tf->localRotation * settings.tipOffsetRotation).Normalized();
                    }
                    const auto* parent = std::as_const(world).Get<ParentComponent>(current);
                    current = parent ? parent->parent : NULL_ENTITY;
                }
                settings.target = worldToSkeleton.TransformPoint(targetWorld);
                if (const EntityID pole = ResolveGuidObject(world, ik->poleGuid, ik->poleEntity, ik->poleRetry); pole.IsValid())
                {
                    settings.hasPole = true;
                    settings.pole = worldToSkeleton.TransformPoint(
                        WorldFromLocalTransforms(world, pole).TransformPoint(math::Vec3::Zero()));
                }
                if (ik->matchRotation && targetEntity.IsValid())
                {
                    settings.matchRotation = true;
                    settings.targetRotation = (WorldRotationFromLocalTransforms(world, skeletonParent).Conjugate() *
                                               WorldRotationFromLocalTransforms(world, targetEntity)).Normalized();
                }
                settings.weight = weight;

                const TwoBoneIkResult result = SolveTwoBoneIk(*skeleton, rt.corrected, settings, m_ikScratch);
                if (!result.solved)
                    continue;
                any = true;
                ik->solved = true;
                ik->targetWorld = targetWorld;
                ik->rootWorld = skeletonWorld.TransformPoint(result.root);
                ik->midWorld = skeletonWorld.TransformPoint(result.mid);
                ik->tipWorld = skeletonWorld.TransformPoint(result.tip);
                ik->distanceLeft = (ik->tipWorld - targetWorld).Length();
                // At the target: within half a percent of the chain's length.
                const float chainLength = (ik->midWorld - ik->rootWorld).Length() + (ik->tipWorld - ik->midWorld).Length();
                ik->reached = ik->distanceLeft <= 0.005f * chainLength;
            }
        }

        if (any)
        {
            rt.correctionShown = true;
            ShowControllerPose(world, animator, rt, m_registry, rt.corrected);
        }
        else if (rt.correctionShown)
        {
            rt.correctionShown = false;
            ShowControllerPose(world, animator, rt, m_registry, rt.output);
        }
        first = end;
    }
}

} // namespace engine::addons::animation
