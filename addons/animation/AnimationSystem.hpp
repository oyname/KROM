#pragma once
// =============================================================================
// KROM Engine - addons/animation/AnimationSystem.hpp
// Animations-ECS-System — einmal pro Frame aufrufen, vor RenderFrame.
//
// Zwei unabhängige Pfade, abhängig von den Komponenten der Entity:
//
// Node-Animation (AnimationPlayerComponent allein):
//   • Verwaltet Wiedergabezeit (play/pause/looping/speed)
//   • Baut Binding-Cache (nodeBindings) per NameComponent-Scan — einmalig
//   • Sampelt jeden Channel mit AnimationEvaluator und schreibt das Ergebnis
//     direkt in TransformComponent der Ziel-Entity → setzt dirty = true
//   → TransformSystem propagiert World-Transforms im nächsten Update
//
// Skelett-Animation (AnimationPlayerComponent + SkinComponent):
//   • Sampelt Channels per Bone-Index mit AnimationSampler::SampleForSkeleton
//   • Evaluiert Skelett-Hierarchie mit SkeletonPoseEvaluator
//   • Schreibt skin.bonePalette — SkinningSystem lädt diese per Frame auf GPU
// =============================================================================
#include "addons/animation/AnimationComponents.hpp"
#include "addons/animation/AnimationController.hpp"
#include "addons/animation/AnimationRetarget.hpp"
#include "assets/AssetRegistry.hpp"
#include "ecs/World.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace engine::addons::animation {

// A clip event the playback passed in the last Update/UpdatePlayer. The pointer
// refers to the clip in the registry and is valid until the next update.
struct FiredAnimationEvent
{
    EntityID                       entity = NULL_ENTITY;   // the animator
    const assets::AnimationEvent*  event  = nullptr;
};

// The skeleton an animator poses: that of its own skin, else of the first skin
// below it. nullptr without one.
[[nodiscard]] const assets::SkeletonAsset* FindAnimatorSkeleton(const ecs::World& world, const assets::AssetRegistry& registry,
                                                                EntityID animator);

class AnimationSystem
{
public:
    explicit AnimationSystem(const assets::AssetRegistry& registry) noexcept
        : m_registry(registry)
    {}

    // dt in Sekunden. Muss außerhalb des ECS-ReadPhase aufgerufen werden
    // (schreibt TransformComponent und AnimationPlayerComponent).
    void Update(ecs::World& world, float dt);

    // Where controllers (*.animctrl) are read from, and how a clip that is not
    // registered yet gets imported (e.g. mesh_renderer::ImportModelAnimationAssets).
    void SetAssetSources(const std::filesystem::path& assetRoot,
                         std::function<bool(const std::string& clipAssetPath)> importClip);
    [[nodiscard]] AnimationControllerLibrary& Controllers() noexcept { return m_controllers; }
    // Retarget maps (*.retarget) of the animators, read from the same asset root.
    [[nodiscard]] RetargetMapLibrary& RetargetMaps() noexcept { return m_retargetMaps; }
    // The clip an animator with `map` plays in place of `clip` on `skeleton`: the
    // clip converted for that skeleton (once; figures of the same model share it),
    // or null when the clip fits the skeleton as it is, or without map or source
    // skeleton.
    [[nodiscard]] std::shared_ptr<const assets::AnimationClip> RetargetedClip(
        AnimationHandle clip, SkeletonHandle skeleton, const std::shared_ptr<const RetargetMapAsset>& map);
    // Loads and binds the player's controller now (scripts before the first
    // Update). False without controller or if it cannot be loaded.
    bool EnsureControllerBound(ecs::World& world, EntityID entity, AnimationPlayerComponent& player);
    // Advances one player's controller by dt whether it plays or not, with the
    // same evaluation as Update (editor preview of a hidden copy).
    void UpdatePlayer(ecs::World& world, EntityID entity, float dt);
    // Pose corrections on top of the controller pose, after Update and after root
    // motion moved the animators: first the aim constraints (AimConstraintComponent),
    // then foot placement (FootPlacementComponent: pelvis, then legs), then two-bone
    // IK (TwoBoneIkComponent), which sees what the others did. Reads the world
    // places of targets and animators from local transforms (world matrices are
    // still last frame's here). Animators without a correction cost nothing.
    // `ground` is the host's view of the ground for foot placement; without one
    // (editor outside Play, animation window) the feet stay at the animated pose.
    void ApplyPoseCorrections(ecs::World& world, float dt, const IFootGroundQuery* ground = nullptr);
    // Events passed by the last Update or UpdatePlayer, in the order they occurred.
    // Controller: only the state faded into (or playing) fires, a state fading out
    // stays silent. Played backwards (negative speed) nothing fires.
    [[nodiscard]] const std::vector<FiredAnimationEvent>& FiredEvents() const noexcept { return m_fired; }

private:
    const assets::AssetRegistry& m_registry;
    AnimationControllerLibrary   m_controllers;
    RetargetMapLibrary           m_retargetMaps;
    // Converted clips, kept while a figure plays them.
    struct ConvertedClip
    {
        AnimationHandle clip;
        SkeletonHandle  skeleton;
        std::shared_ptr<const RetargetMapAsset> map;
        // The source as it was when converted: clips are replaced in place on reimport.
        const void* channelData = nullptr;
        size_t      channelCount = 0;
        float       duration = 0.f;
        bool        looping = false;
        assets::RootMotionSettings rootMotion;
        std::vector<assets::AnimationEvent> events;
        std::shared_ptr<const assets::AnimationClip> result;
    };
    std::vector<ConvertedClip>   m_convertedClips;
    std::function<bool(const std::string&)> m_importClip;
    std::unordered_map<std::string, bool> m_failedImports;
    std::vector<FiredAnimationEvent> m_fired;   // reused every frame
    // Pose corrections of the frame, sorted by animator (reused every frame).
    struct PoseCorrection
    {
        EntityID animator = NULL_ENTITY;
        EntityID entity = NULL_ENTITY;
        int32_t  tipBone = -1;
        // Order of solving per figure.
        enum class Kind : uint8_t { Aim, FootPlacement, Ik };
        Kind     kind = Kind::Aim;
        int32_t  midBone = -1;    // IK joints
        int32_t  rootBone = -1;
    };
    std::vector<PoseCorrection> m_corrections;
    std::vector<AimChainBone>   m_aimChain;
    AimScratch                  m_aimScratch;
    TwoBoneIkScratch            m_ikScratch;

    AnimationClipInfo ResolveClip(const std::string& clipAssetPath);
    void UpdateController(ecs::World& world, EntityID entity, AnimationPlayerComponent& player, float dt);

    // Baut nodeBindings-Cache für alle Channels eines Clips.
    // Scannt die World nach NameComponent == channel.targetName.
    static void RebuildBindings(
        const ecs::World&               world,
        EntityID                        owner,
        const assets::AnimationClip&    clip,
        AnimationPlayerComponent&       player);
};

} // namespace engine::addons::animation
