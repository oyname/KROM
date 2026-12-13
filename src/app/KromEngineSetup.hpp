#pragma once
#include "krom.h"
#include "KromRenderSettings.hpp"
#include "KromRuntimeMaterials.hpp"

#include "core/ProjectSettings.hpp"
#include "ecs/ComponentMeta.hpp"
#include "renderer/MaterialSystem.hpp"
#include "renderer/RenderSystem.hpp"

#include <filesystem>

// Engine setup steps of Krom::Graphics() that only configure existing objects:
// registering the component types, registering the render features chosen by
// GraphicsConfig, and the default tonemap material. The module owns no state.
// The steps that create the objects of the wrapper State (platform, render loop,
// asset pipeline, world) and their order stay in EnsureInitialized().
namespace Krom::internal {

// References into the wrapper State; built per call, never stored.
struct EngineSetupContext
{
    const GraphicsConfig& config;
    RenderSettingsState& render;                       // feature resources, render options
    engine::renderer::RenderSystem& renderSystem;
    const std::filesystem::path& assetRoot;            // asset root of the probe feature
    const engine::ProjectSettings& projectSettings;    // render options of a loaded project
    bool editorLiveStateEnabled = false;
    bool& featuresRegistered;
    bool& forwardPlusActive;
};

// Registers every component type of the engine once (componentsRegistered).
void RegisterEngineComponents(engine::ecs::ComponentMetaRegistry& componentRegistry, bool& componentsRegistered);

// Registers the render features once (ctx.featuresRegistered); false (logged)
// when a feature cannot be registered.
bool RegisterEngineFeatures(const EngineSetupContext& ctx);

// Registers the default tonemap material; does nothing without an asset root.
// False (logged) when the engine tonemap shaders cannot be loaded.
bool InitializeTonemapMaterial(const RuntimeMaterialContext& materials,
                               const std::filesystem::path& assetRoot,
                               engine::renderer::RenderSystem& renderSystem,
                               engine::renderer::MaterialSystem& materialSystem);

} // namespace Krom::internal
