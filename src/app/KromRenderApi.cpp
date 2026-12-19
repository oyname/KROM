#include "KromRenderApi.hpp"

#include "addons/camera/CameraViewBuilder.hpp"
#include "addons/postprocess/PostProcessVolumeComponent.hpp"
#include "addons/probes/ProbeBake.hpp"
#include "addons/probes/ProbeComponents.hpp"
#include "addons/probes/ProbeFeature.hpp"
#include "core/Debug.hpp"
#include "ecs/Components.hpp"
#include "renderer/runtime/MaterialRuntimeBridge.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace Krom::internal {

engine::renderer::EnvironmentHandle CreateEnvironmentFromHDR(const RenderApiContext& ctx,
                                                             const char* path,
                                                             float intensity,
                                                             bool enableIBL)
{
    if (!path || !ctx.assetPipeline)
        return engine::renderer::EnvironmentHandle::Invalid();

    const LPTEXTURE hdrTexture = Krom::LoadTexture(path);
    if (!hdrTexture.IsValid())
        return engine::renderer::EnvironmentHandle::Invalid();

    ctx.assetPipeline->UploadPendingGpuAssets();

    engine::renderer::EnvironmentDesc desc{};
    desc.mode = engine::renderer::EnvironmentMode::Texture;
    desc.sourceTexture = hdrTexture;
    desc.intensity = intensity;
    desc.enableIBL = enableIBL;
    return ctx.renderSystem.CreateEnvironment(desc);
}

bool BakeReflectionProbe(const RenderApiContext& ctx, LPENTITY entity, const char* sceneName)
{
#ifndef KROM_NO_PROBES
    if (!ctx.world || !ctx.world->IsAlive(entity) || !ctx.render.probeRuntime)
    {
        engine::Debug::LogError("krom.h: BakeReflectionProbe needs a live entity and the probe feature");
        return false;
    }
    engine::ReflectionProbeComponent* probe = ctx.world->Get<engine::ReflectionProbeComponent>(entity);
    if (!probe)
        probe = &ctx.world->Add<engine::ReflectionProbeComponent>(entity, engine::ReflectionProbeComponent{});
    if (probe->probeId == 0u)
        probe->probeId = engine::addons::probes::GenerateProbeId();
    probe->bakedDataPath = engine::addons::probes::MakeProbeDataPath(sceneName ? sceneName : "", probe->probeId);

    ctx.transformSystem.Update(*ctx.world);
    const auto* xf = ctx.world->Get<engine::WorldTransformComponent>(entity);
    engine::renderer::RenderSystem& renderSystem = ctx.renderSystem;
    const engine::renderer::ISwapchain* swapchain = renderSystem.GetSwapchain();
    engine::renderer::RenderView view{};
    if (!xf || !swapchain || !engine::addons::camera::BuildPrimaryRenderView(
            *ctx.world, swapchain->GetWidth(), swapchain->GetHeight(), view, ctx.cameraOptions))
    {
        engine::Debug::LogError("krom.h: BakeReflectionProbe needs a main camera");
        return false;
    }

    engine::addons::probes::ProbeBakeRequest request{};
    request.position = xf->position;
    request.extents = probe->extents;
    request.resolution = probe->resolution;
    request.relativePath = probe->bakedDataPath;
    request.inputHash = engine::addons::probes::ComputeProbeInputHash(*ctx.world, entity);
    // Pass 1: global IBL only; pass 2 (if set): lit by the probes of pass 1.
    const uint32_t passes = ctx.render.probeRuntime->GetSettings().bakePasses >= 2u ? 2u : 1u;
    for (uint32_t pass = 1u; pass <= passes; ++pass)
    {
        request.lightWithProbes = pass == 2u;
        std::string error;
        if (!engine::addons::probes::BakeProbeBlocking(renderSystem, *ctx.world, ctx.materialSystem,
                                                        ctx.timing, view, *ctx.render.probeRuntime, request,
                                                        &ctx.jobSystem, &error))
        {
            engine::Debug::LogError("krom.h: BakeReflectionProbe failed: %s", error.c_str());
            return false;
        }
    }
    return true;
#else
    (void)ctx; (void)entity; (void)sceneName;
    return false;
#endif
}

bool SetPostProcessWeight(engine::ecs::World* world, LPENTITY entity, float weight)
{
    auto* volume = (world && world->IsAlive(entity))
        ? world->Get<engine::PostProcessVolumeComponent>(entity) : nullptr;
    if (!volume)
        return false;
    volume->weight = std::isfinite(weight) ? std::clamp(weight, 0.0f, 1.0f) : 0.0f;
    return true;
}

float GetPostProcessWeight(engine::ecs::World* world, LPENTITY entity)
{
    const auto* volume = (world && world->IsAlive(entity))
        ? world->Get<engine::PostProcessVolumeComponent>(entity) : nullptr;
    return volume ? volume->weight : 0.0f;
}

void SetActiveEnvironment(const RenderApiContext& ctx, engine::renderer::EnvironmentHandle environment)
{
    if (environment.IsValid())
    {
        ctx.activeEnvironment = environment;
        ctx.renderSystem.SetActiveEnvironment(environment);
    }
}

void WarmUpShaders(const RenderApiContext& ctx)
{
    if (!ctx.initialized || !ctx.assetPipeline)
        return;

    // Parallel-kompiliert Shader-Caches (Job-System) und lädt Texturen hoch.
    // BuildPendingShaderCaches() füllt compiledArtifacts in den ShaderAssets —
    // danach braucht PrepareShaderAsset() nur noch CreateShaderFromBytecode().
    ctx.assetPipeline->UploadPendingGpuAssets();

    engine::renderer::ShaderRuntime& shaderRuntime =
        ctx.renderSystem.GetShaderRuntime();
    const engine::renderer::MaterialSystemShaderMaterialSource materialSource(ctx.materialSystem);

    // Nur Shader hochladen, die die aktuelle Szene tatsächlich benötigt.
    std::vector<engine::ShaderHandle> shaderRequests;
    (void)shaderRuntime.CollectShaderRequests(materialSource, shaderRequests);
    (void)shaderRuntime.CommitShaderRequests(shaderRequests);

    (void)shaderRuntime.PrepareAllMaterials(materialSource);
}

void SetParallelShaderCompiles(const RenderApiContext& ctx, bool enabled)
{
    if (!ctx.initialized)
        return;
    ctx.renderSystem.GetShaderRuntime().SetAsyncShaderCompileJobs(
        enabled ? &ctx.jobSystem : nullptr);
}

bool ShaderCompilesPending(const RenderApiContext& ctx)
{
    return ctx.initialized &&
        ctx.renderSystem.GetShaderRuntime().HasPendingShaderCompiles();
}

} // namespace Krom::internal
