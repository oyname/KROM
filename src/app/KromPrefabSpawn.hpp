#pragma once
#include "krom.h"
#include "KromAssetApi.hpp"
#include "KromRuntimeMaterials.hpp"

#include "addons/prefab/Prefab.hpp"
#include "addons/script/ScriptRegistry.hpp"
#include "assets/AssetPipeline.hpp"
#include "assets/AssetRegistry.hpp"
#include "ecs/World.hpp"
#include "scene/BoundsSystem.hpp"
#include "scene/TransformSystem.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

// Prefab spawns of the krom.h wrapper: the script spawn (IScriptContext::
// InstantiatePrefab, with a cache of parsed prefab files) and the export warm-up
// SpawnShaderWarmupAssets, which instantiates every prefab of the asset root the
// same way, without scripts. The module owns no state; the prefab cache lives in
// the wrapper State (cleared by SetAssetRoot and Shutdown) and is passed in.
namespace Krom::internal {

// Asset counts of the registry stores a parsed prefab resolves its handles from.
struct PrefabRegistryCounts
{
    size_t meshes = 0u, materials = 0u, skeletons = 0u, animations = 0u;
    bool operator==(const PrefabRegistryCounts&) const = default;
};

// Parsed prefab file of a script spawn (InstantiatePrefabForScript). Reused while
// the file's write time and size stay the same.
struct PrefabCacheEntry
{
    // Shared: an instantiation in progress keeps its prefab when the entry is replaced.
    std::shared_ptr<const engine::addons::prefab::PrefabAsset> prefab;
    std::filesystem::file_time_type     writeTime{};
    std::uintmax_t                      fileSize = 0u;
    // Parsing looks the handles up in the registry by path. A path without a
    // registered asset (model not imported yet) is resolved again by parsing
    // anew once the registry has gained or lost assets since.
    PrefabRegistryCounts                registryCounts{};
};

// Keyed by the resolved file path (UTF-8). Holds registry handles.
using PrefabCache = std::unordered_map<std::string, PrefabCacheEntry>;

// References into the wrapper State; built per call, never stored.
struct PrefabSpawnContext
{
    engine::ecs::World* world = nullptr;                       // null before Graphics()
    engine::assets::AssetPipeline* assetPipeline = nullptr;    // null before Graphics()
    engine::assets::AssetRegistry& assetRegistry;
    const std::filesystem::path& assetRoot;
    engine::script::ScriptRegistry& scriptAddonRegistry;
    PrefabCache& prefabCache;
    RuntimeMaterialContext materials;
};

struct WarmupContext
{
    bool initialized = false;                                  // State::initialized
    engine::TransformSystem& transformSystem;
    engine::BoundsSystem& boundsSystem;
    PrefabSpawnContext spawn;
    AssetContext assets;                                       // CreateProceduralEntity
};

// Instantiates the prefab file (relative paths below ctx.assetRoot) at the given
// transform; scripts of the prefab get script objects only with attachScripts.
// World transforms and bounds of the new entities are valid on return. Null on
// failure (logged).
[[nodiscard]] LPENTITY InstantiatePrefabForScript(const PrefabSpawnContext& ctx,
                                                  std::string_view prefabAssetPath,
                                                  const engine::math::Vec3& position,
                                                  const engine::math::Quat& rotation,
                                                  const engine::math::Vec3& scale,
                                                  bool attachScripts = true);

// --- krom.h functions --------------------------------------------------------
// Same behaviour as the krom.h function of the same name.
int SpawnShaderWarmupAssets(const WarmupContext& ctx);

} // namespace Krom::internal
