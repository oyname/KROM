#include "KromEngineSetup.hpp"

#include "addons/animation/AnimationComponents.hpp"
#include "addons/audio/AudioComponents.hpp"
#include "addons/camera/CameraComponents.hpp"
#include "addons/contact_shadow/ContactShadowFeature.hpp"
#include "addons/forward/ForwardFeature.hpp"
#include "addons/gtao/GtaoFeature.hpp"
#include "addons/lighting/LightingComponents.hpp"
#include "addons/lighting/LightingFeature.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "addons/mesh_renderer/MeshRendererFeature.hpp"
#include "addons/particles/ParticleComponents.hpp"
#include "addons/physics/PhysicsComponents.hpp"
#include "addons/postprocess/PostProcessVolumeComponent.hpp"
#include "addons/prefab/PrefabInstanceComponent.hpp"
#include "addons/probes/ProbeComponents.hpp"
#include "addons/probes/ProbeFeature.hpp"
#include "addons/radiance_cascades/RadianceCascadesFeature.hpp"
#include "addons/script/ScriptList.hpp"
#include "addons/shadow/ShadowFeature.hpp"
#include "addons/ssr/SsrFeature.hpp"
#include "addons/hiz/HiZFeature.hpp"
#include "addons/surface_cache/SurfaceCacheFeature.hpp"
#include "addons/ui/UiLayoutComponent.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "ecs/Components.hpp"
#include "renderer/MaterialDomain.hpp"
#include "renderer/runtime/MaterialRuntimeBridge.hpp"

using engine::PathToUtf8;

namespace Krom::internal {

void RegisterEngineComponents(engine::ecs::ComponentMetaRegistry& componentRegistry, bool& componentsRegistered)
{
    if (componentsRegistered)
        return;

    engine::RegisterCoreComponents(componentRegistry);
    engine::RegisterAnimationComponents(componentRegistry);
    engine::RegisterCameraComponents(componentRegistry);
    engine::RegisterMeshRendererComponents(componentRegistry);
    engine::RegisterLightingComponents(componentRegistry);
    engine::ecs::RegisterComponent<engine::script::ScriptList>(componentRegistry, "ScriptList");
    engine::RegisterPhysicsComponents(componentRegistry);
    engine::RegisterAudioComponents(componentRegistry);
    engine::RegisterParticleComponents(componentRegistry);
    engine::RegisterProbeComponents(componentRegistry);
    engine::RegisterPostProcessComponents(componentRegistry);
    engine::RegisterUiComponents(componentRegistry);
    engine::RegisterPrefabInstanceComponent(componentRegistry);
    componentsRegistered = true;
}

bool RegisterEngineFeatures(const EngineSetupContext& ctx)
{
    if (ctx.featuresRegistered)
        return true;

    using namespace engine;

    ctx.forwardPlusActive = ctx.config.enableForwardPlus;

    renderer::addons::forward::ForwardFeatureConfig forwardConfig{};
    forwardConfig.clearColorValue = ctx.config.clearColor;
    forwardConfig.enableEnvironmentBackground = true;
    forwardConfig.enableBloom = true;
    forwardConfig.bloomThreshold = 1.0f;
    forwardConfig.bloomIntensity = kRuntimeBloomIntensity;
    forwardConfig.bloomBlurRadius = 1.0f;
    forwardConfig.tonemapSettings = ctx.render.effectiveTonemapSettings;
    forwardConfig.autoExposureStatus = ctx.render.autoExposureStatus;
    forwardConfig.msaaSettings = ctx.render.msaaSettings;
    forwardConfig.postAASettings = ctx.render.postAASettings;
    forwardConfig.shadingSettings = ctx.render.shadingSettings;
    forwardConfig.gpuDrawSettings = ctx.render.gpuDrawSettings;
    forwardConfig.hizResources = ctx.render.hizResources;
    forwardConfig.mode = ctx.forwardPlusActive
        ? renderer::addons::forward::ForwardRendererMode::ForwardPlus
        : renderer::addons::forward::ForwardRendererMode::Forward;

    addons::shadow::ShadowFeatureConfig shadowConfig{};
    shadowConfig.maxShadowLights = ctx.config.maxShadowLights;
    shadowConfig.maxShadowViews = ctx.config.maxShadowViews;
    shadowConfig.quality = ctx.render.shadowQuality;
    // Made here: ray-traced point/spot shadows trace it (registered below).
    ctx.render.sceneBvhResources = std::make_shared<renderer::addons::scene_bvh::SceneBvhResources>();
    shadowConfig.sceneBvh = ctx.render.sceneBvhResources;
    shadowConfig.forwardPlus = ctx.forwardPlusActive;

    renderer::RenderSystem& renderSystem = ctx.renderSystem;
    if (!renderSystem.RegisterFeature(addons::mesh_renderer::CreateMeshRendererFeature()) ||
        !renderSystem.RegisterFeature(addons::lighting::CreateLightingFeature()) ||
        !renderSystem.RegisterFeature(addons::shadow::CreateShadowFeature(shadowConfig)) ||
        !renderSystem.RegisterFeature(renderer::addons::forward::CreateForwardFeature(forwardConfig)))
    {
        Debug::LogError("krom.h: failed to register core render features");
        return false;
    }

    if (ctx.config.enableGtao)
    {
        if (!renderSystem.RegisterFeature(renderer::addons::gtao::CreateGtaoFeature(&ctx.render.gtaoResources)))
        {
            Debug::LogError("krom.h: failed to register GTAO feature");
            return false;
        }
    }

    if (!renderSystem.RegisterFeature(renderer::addons::scene_bvh::CreateSceneBvhFeature(ctx.render.sceneBvhResources)))
    {
        Debug::LogError("Failed to register scene BVH feature");
        return false;
    }
    if (ctx.config.enableContactShadows &&
        !renderSystem.RegisterFeature(renderer::addons::contact_shadow::CreateContactShadowFeature(
            &ctx.render.contactShadowResources, ctx.render.sceneBvhResources)))
    {
        Debug::LogError("krom.h: failed to register contact shadow feature");
        return false;
    }

    // Dynamic GI (as in the editor): the radiance cascades build on the surface cache.
    if (ctx.config.enableGlobalIllumination)
    {
        if (!renderSystem.RegisterFeature(renderer::addons::surface_cache::CreateSurfaceCacheFeature(
                &ctx.render.surfaceCacheResources, ctx.render.sceneBvhResources)))
        {
            Debug::LogError("krom.h: failed to register surface cache feature");
            return false;
        }
        if (ctx.render.surfaceCacheResources &&
            !renderSystem.RegisterFeature(renderer::addons::radiance_cascades::CreateRadianceCascadesFeature(
                ctx.render.surfaceCacheResources, &ctx.render.radianceCascades)))
        {
            Debug::LogError("krom.h: failed to register radiance cascades feature");
            return false;
        }
    }

    // Hi-Z before its users (SSR, GPU culling): same phase, registration order.
    if (!renderSystem.RegisterFeature(renderer::addons::hiz::CreateHiZFeature(&ctx.render.hizResources)))
    {
        Debug::LogError("krom.h: failed to register Hi-Z feature");
        return false;
    }
    // SSR after GTAO: it adds to the scene composite GTAO creates.
    if (!renderSystem.RegisterFeature(renderer::addons::ssr::CreateSsrFeature(&ctx.render.ssrResources)))
    {
        Debug::LogError("krom.h: failed to register SSR feature");
        return false;
    }
    if (ctx.render.ssrResources)
        ctx.render.ssrResources->hiz = ctx.render.hizResources;   // Hi-Z trace mode

    if (!renderSystem.RegisterFeature(engine::addons::probes::CreateProbeFeature(&ctx.render.probeRuntime)))
    {
        Debug::LogError("krom.h: failed to register probe feature");
        return false;
    }
    if (ctx.render.probeRuntime && !ctx.assetRoot.empty())
        ctx.render.probeRuntime->SetAssetRoot(PathToUtf8(ctx.assetRoot));
    // GTAO and the probes exist only now; LoadProject may have run before.
    if (ctx.projectSettings.renderingStored)
        ApplyProjectRenderSettings(ctx.render, ctx.projectSettings.rendering, ctx.editorLiveStateEnabled);
    Debug::Log("krom.h: render quality '%s' (MSAA %u, post-AA %u, GTAO %d, SSR %d, contact shadows %d, GI %d)%s",
               engine::RenderQualityLevelName(Krom::GetQualityLevel()), Krom::GetMsaa(), static_cast<unsigned>(Krom::GetPostAA()),
               Krom::GetGtaoEnabled() ? 1 : 0, Krom::GetSsrEnabled() ? 1 : 0, Krom::GetContactShadowsEnabled() ? 1 : 0,
               Krom::GetGlobalIlluminationEnabled() ? 1 : 0,
               ctx.render.userQualityLevel && !ctx.editorLiveStateEnabled ? ", player's level" : "");

    ctx.featuresRegistered = true;
    return true;
}

bool InitializeTonemapMaterial(const RuntimeMaterialContext& materials,
                               const std::filesystem::path& assetRoot,
                               engine::renderer::RenderSystem& renderSystem,
                               engine::renderer::MaterialSystem& materialSystem)
{
    // Kein Asset-Root gesetzt — Tonemap-Pass ueberspringen.
    // Das Fenster oeffnet sich trotzdem; Rendering ohne Post-Processing ist moeglich.
    // SetAssetRoot() muss vor Graphics() gesetzt werden wenn Rendering gewuenscht ist.
    if (assetRoot.empty())
        return true;

    const char* tonemapVsPath = "fullscreen.vs.hlsl";
    const char* tonemapPsPath = "passthrough.ps.hlsl";

    const engine::ShaderHandle tonemapVs =
        LoadEngineShader(materials, tonemapVsPath, engine::assets::ShaderStage::Vertex);
    const engine::ShaderHandle tonemapPs =
        LoadEngineShader(materials, tonemapPsPath, engine::assets::ShaderStage::Fragment);
    if (!tonemapVs.IsValid() || !tonemapPs.IsValid())
    {
        engine::Debug::LogError("krom.h: failed to load tonemap shaders from asset root '%s'",
            PathToUtf8(assetRoot).c_str());
        return false;
    }

    engine::renderer::MaterialParam tonemapSampler{};
    tonemapSampler.name = "linearclamp";
    tonemapSampler.type = engine::renderer::MaterialParam::Type::Sampler;
    tonemapSampler.samplerIdx = 0u;

    const engine::renderer::ISwapchain* swapchain = renderSystem.GetSwapchain();
    const engine::renderer::Format backbufferFormat = swapchain
        ? swapchain->GetBackbufferFormat()
        : engine::renderer::Format::BGRA8_UNORM_SRGB;

    engine::renderer::MaterialDesc tonemapDesc{};
    engine::renderer::MaterialRuntimeDesc tonemapRuntime{};
    tonemapDesc.name = "KromTonemap";
    tonemapDesc.domain = engine::renderer::MaterialDomain::Postprocess;
    tonemapDesc.renderPolicy.depth.test = false;
    tonemapDesc.renderPolicy.depth.write = false;
    tonemapDesc.renderPolicy.cull.mode = engine::renderer::MaterialCullMode::None;
    tonemapDesc.renderPolicy.castShadows = false;
    tonemapDesc.renderPolicy.receiveShadows = false;
    tonemapDesc.parameters.push_back(tonemapSampler);

    tonemapRuntime.renderPass = engine::renderer::StandardRenderPasses::Postprocess();
    tonemapRuntime.vertexShader = tonemapVs;
    tonemapRuntime.fragmentShader = tonemapPs;
    tonemapRuntime.colorFormat = backbufferFormat;
    tonemapRuntime.depthFormat = engine::renderer::Format::Unknown;

    const engine::MaterialHandle material =
        engine::renderer::MaterialRuntimeBridge::RegisterMaterial(
            materialSystem,
            std::move(tonemapDesc),
            tonemapRuntime);
    renderSystem.SetDefaultTonemapMaterial(material, materialSystem);
    return material.IsValid();
}

} // namespace Krom::internal
