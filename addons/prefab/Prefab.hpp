#pragma once
// =============================================================================
// KROM Engine - addons/prefab/Prefab.hpp
// Lightweight prefab recipe and ECS instantiation helpers.
// =============================================================================
#include "addons/audio/AudioComponents.hpp"
#include "addons/camera/CameraComponents.hpp"
#include "addons/lighting/LightingComponents.hpp"
#include "addons/particles/ParticleComponents.hpp"
#include "addons/physics/PhysicsComponents.hpp"
#include "addons/animation/AimConstraint.hpp"
#include "addons/animation/TwoBoneIk.hpp"
#include "addons/animation/FootPlacement.hpp"
#include "addons/postprocess/PostProcessVolumeComponent.hpp"
#include "addons/ui/UiLayoutComponent.hpp"
#include "addons/script/ScriptRegistry.hpp"
#include "assets/AssetImporter.hpp"
#include "core/Types.hpp"
#include "core/Math.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#include <utility>

namespace engine::assets { class AssetRegistry; class AssetPipeline; }
namespace engine::ecs { class World; }

namespace engine::addons::prefab {

struct PrefabEntityRecord
{
    std::string id;
    std::string sourceGuid;
    // A nested instance keeps its own recipe/bindings when captured in an outer
    // prefab. Its GUID bindings are remapped at instantiation.
    std::string nestedPrefabJson;
    struct ScriptRecord
    {
        std::string className;
        std::string instanceName;
        bool        enabled = true;
        std::unordered_map<std::string, script::ScriptFieldValue> fieldValues;
    };

    std::string name;
    int32_t parentIndex = -1;

    math::Vec3 localPosition{0.f, 0.f, 0.f};
    math::Quat localRotation = math::Quat::Identity();
    math::Vec3 localScale{1.f, 1.f, 1.f};
    bool inheritParentScale = true;

    MeshHandle  mesh;
    std::string meshAssetPath; // Registry-Pfad des Meshes (z.B. "model.glb#mesh/0")
    bool meshVisible = true;
    bool castShadows = true;
    bool receiveShadows = true;
    uint32_t layerMask = 1u;
    MaterialHandle material;
    std::string materialAssetPath;
    std::string materialOverrideSource;
    std::string baseColorTexturePath;
    uint32_t materialSubmeshIndex = 0u;

    // Per-Submesh-Material-Overrides (entspricht MaterialComponent::slotOverrides)
    struct SlotOverride
    {
        uint32_t    submeshIndex  = 0u;
        MaterialHandle material;
        std::string materialAssetPath;
    std::string materialOverrideSource;
    };
    std::vector<SlotOverride> slotOverrides;

    SkeletonHandle skeleton;
    std::string skeletonAssetPath;
    AnimationHandle animation;
    std::string animationAssetPath;
    std::string animationControllerPath;   // "*.animctrl"; empty: single clip

    bool active = true;
    bool visible = true;
    bool addBounds = false;
    math::Vec3 boundsCenterLocal{0.f, 0.f, 0.f};
    math::Vec3 boundsExtentsLocal{1.f, 1.f, 1.f};
    bool addObb = false;
    math::Vec3 obbCenterOffset{0.f, 0.f, 0.f};
    math::Vec3 obbHalfExtents{0.5f, 0.5f, 0.5f};
    math::Quat obbOrientation = math::Quat::Identity();
    bool showObbInEditor = false;
    bool obbIsTrigger = false;
    bool playAnimation = false;
    bool loopAnimation = true;
    bool applyRootMotion = false;          // animator: clips with root motion move the object
    std::string animationRetargetMap;      // animator: "*.retarget"; empty: none
    std::vector<ScriptRecord> scripts;

    // Physics-Addon (nur Daten, keine Simulation)
    std::optional<RigidBodyComponent>       rigidBody;
    std::optional<ColliderComponent>        collider;   // Core; older files: sphere/capsule/solid OBB
    std::optional<CharacterControllerComponent> characterController;

    // Audio-Addon (nur Daten)
    std::optional<AudioSourceComponent>     audioSource;
    std::optional<AudioListenerComponent>   audioListener;

    // Partikel-Addon (nur Daten)
    std::optional<ParticleEmitterComponent> particleEmitter;
    // Post-process add-on (data only)
    std::optional<PostProcessVolumeComponent> postProcessVolume;
    std::optional<UiLayoutComponent>        uiLayout;
    std::optional<AimConstraintComponent> aimConstraint;   // target: GUID inside the prefab, remapped per instance
    std::optional<TwoBoneIkComponent> twoBoneIk;           // target, pole: GUIDs inside the prefab, remapped per instance
    std::optional<FootPlacementComponent> footPlacement;
    std::optional<CameraComponent> camera;
    std::optional<LightComponent> light;
};

struct PrefabAsset
{
    std::string name = "Prefab";
    std::vector<PrefabEntityRecord> records;
    uint32_t rootIndex = 0u;

    [[nodiscard]] bool Empty() const noexcept { return records.empty(); }
    [[nodiscard]] int32_t FindEntity(std::string_view name) const noexcept;
};

struct PrefabInstance
{
    EntityID root = NULL_ENTITY;
    std::vector<EntityID> entities;

    [[nodiscard]] bool IsValid() const noexcept { return root.IsValid(); }
};

struct PrefabBuildOptions
{
    std::string name = "Prefab";
    // Force a separate root. Otherwise, reuse a single root when it can own placement.
    bool createSyntheticRoot = true;
    bool playFirstAnimation = true;
    bool loopAnimations = true;
};

struct PrefabInstantiateOptions
{
    math::Vec3 position{0.f, 0.f, 0.f};
    math::Quat rotation = math::Quat::Identity();
    math::Vec3 scale{1.f, 1.f, 1.f};
    bool active = true;
    script::ScriptRegistry* scriptRegistry = nullptr;
    // false: options transform is relative to the stored root transform.
    // true: options contains the exact scene placement (editor live refresh).
    bool replaceRootTransform = false;
    std::string prefabAssetPath;
};

// Pipeline used while reading prefabs (files, embedded baselines):
//  - "<model>#<kind>/<n>" paths below the asset root are rewritten relative to it,
//    so the next save stores portable references;
//  - "<model>#skeleton/<n>" and "#animation/<n>" that are not in the registry yet are
//    imported from the model (meshes resolve later via ResolveMeshAssetBindings).
// Set by editor and runtime once their pipeline exists; nullptr disables both.
void SetPrefabAssetPipeline(assets::AssetPipeline* pipeline) noexcept;

[[nodiscard]] PrefabAsset BuildPrefabFromImportedBundle(
    assets::ImportedAssetBundle bundle,
    assets::AssetRegistry& registry,
    const PrefabBuildOptions& options = {});

[[nodiscard]] PrefabAsset BuildPrefabFromWorldEntity(
    const ecs::World& world,
    EntityID root,
    const std::string& name = {},
    const assets::AssetRegistry* registry = nullptr,
    const script::ScriptRegistry* scriptRegistry = nullptr);

[[nodiscard]] PrefabInstance InstantiatePrefab(
    ecs::World& world,
    const PrefabAsset& prefab,
    const PrefabInstantiateOptions& options = {});

void ResetPrefabInstance(
    ecs::World& world,
    const PrefabAsset& prefab,
    const PrefabInstance& instance,
    const PrefabInstantiateOptions& options = {});

// Attach a persistent source link, then merge later source changes in place.
struct OverrideField
{
    EntityID entity;
    std::string record, path, source, instance;
    bool conflict;
    bool operator==(const OverrideField&) const = default;
};

struct OverridePlan
{
    std::vector<OverrideField> fields;
    PrefabAsset baseline, source;
    struct Edit { EntityID entity; PrefabEntityRecord before, after; };
    std::vector<Edit> edits;
};

// A negative index selects all properties. Inspection and preparation never mutate the world.
bool PlanOverrides(ecs::World& world, EntityID root, assets::AssetRegistry& registry,
                   script::ScriptRegistry* scripts, const PrefabAsset& source, OverridePlan& plan,
                   int index = -1, bool apply = false);
void CommitOverrides(ecs::World& world, EntityID root, assets::AssetRegistry& registry,
                     script::ScriptRegistry* scripts, const OverridePlan& plan, int index);

void LinkPrefabInstance(ecs::World& world, const PrefabAsset& prefab,
                        const PrefabInstance& instance, const std::string& assetPath,
                        bool overrideTransform = true);
void RebindDuplicatedPrefabEntities(ecs::World& world,
    const std::vector<std::pair<EntityID, EntityID>>& sourceCopies);
[[nodiscard]] bool SynchronizePrefabInstance(ecs::World& world, EntityID root,
    const PrefabAsset& prefab, assets::AssetRegistry& registry,
    script::ScriptRegistry* scripts = nullptr, std::string* outError = nullptr,
    bool preserveLocalOverrides = true);

void DestroyPrefabInstance(
    ecs::World& world,
    const PrefabInstance& instance);

[[nodiscard]] std::string SerializePrefabToJson(const PrefabAsset& prefab);
[[nodiscard]] bool DeserializePrefabFromJson(
    const std::string& json,
    assets::AssetRegistry& registry,
    PrefabAsset& outPrefab,
    std::string* outError = nullptr);

// Zerstoert eine Prefab-Instanz ausgehend von der Root-Entity (BFS ueber Children).
// Sicherer als DestroyPrefabInstance wenn kein PrefabInstance-Handle mehr vorliegt.
void DestroyPrefabInstanceFromRoot(
    ecs::World& world,
    EntityID    root);

[[nodiscard]] bool SavePrefabToFile(
    const PrefabAsset& prefab,
    const std::filesystem::path& path,
    std::string* outError = nullptr);

[[nodiscard]] bool LoadPrefabFromFile(
    const std::filesystem::path& path,
    assets::AssetRegistry& registry,
    PrefabAsset& outPrefab,
    std::string* outError = nullptr);

} // namespace engine::addons::prefab
