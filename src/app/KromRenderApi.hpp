#pragma once
#include "krom.h"
#include "KromRenderSettings.hpp"

#include "addons/camera/CameraViewBuilder.hpp"
#include "assets/AssetPipeline.hpp"
#include "ecs/World.hpp"
#include "jobs/JobSystem.hpp"
#include "platform/StdTiming.hpp"
#include "renderer/MaterialSystem.hpp"
#include "renderer/RenderSystem.hpp"
#include "scene/TransformSystem.hpp"

// Render-environment functions of the krom.h wrapper: environments from HDR
// files and the active environment, the weight of post-process volumes, baking
// reflection probes, and the shader preparation (WarmUpShaders, parallel shader
// compiles). The module owns no state. SetPostProcessWeight / GetPostProcessWeight
// only need the world; everything else takes a RenderApiContext.
namespace Krom::internal {

// References into the wrapper State; built per call, never stored.
struct RenderApiContext
{
    bool initialized = false;                                    // State::initialized
    engine::ecs::World* world = nullptr;                         // null before Graphics()
    engine::assets::AssetPipeline* assetPipeline = nullptr;      // null before Graphics()
    engine::renderer::RenderSystem& renderSystem;
    engine::renderer::MaterialSystem& materialSystem;
    engine::TransformSystem& transformSystem;
    engine::platform::StdTiming& timing;
    engine::jobs::JobSystem& jobSystem;
    const engine::addons::camera::CameraBuildOptions& cameraOptions;
    RenderSettingsState& render;                                 // probeRuntime
    // Shared with the scene manager (scene loads set it, Graphics() restores it).
    engine::renderer::EnvironmentHandle& activeEnvironment;
};

// --- krom.h functions --------------------------------------------------------
// Same behaviour as the krom.h functions of the same name; ctx.world and
// ctx.assetPipeline may be null.

// Loads the texture through Krom::LoadTexture.
[[nodiscard]] engine::renderer::EnvironmentHandle CreateEnvironmentFromHDR(const RenderApiContext& ctx,
                                                                           const char* path,
                                                                           float intensity,
                                                                           bool enableIBL);
void SetActiveEnvironment(const RenderApiContext& ctx, engine::renderer::EnvironmentHandle environment);

bool SetPostProcessWeight(engine::ecs::World* world, LPENTITY entity, float weight);
[[nodiscard]] float GetPostProcessWeight(engine::ecs::World* world, LPENTITY entity);

bool BakeReflectionProbe(const RenderApiContext& ctx, LPENTITY entity, const char* sceneName);

void WarmUpShaders(const RenderApiContext& ctx);
void SetParallelShaderCompiles(const RenderApiContext& ctx, bool enabled);
[[nodiscard]] bool ShaderCompilesPending(const RenderApiContext& ctx);

} // namespace Krom::internal
