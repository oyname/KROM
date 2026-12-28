#include "platform/AssetMetrics.hpp"
#include "platform/AssetFile.hpp"
#include "krom.h"
#include "KromAssetApi.hpp"
#include "KromEngineSetup.hpp"
#include "KromEntityApi.hpp"
#include "KromPrefabSpawn.hpp"
#include "KromProjectState.hpp"
#include "KromRenderApi.hpp"
#include "KromRenderSettings.hpp"
#include "KromRuntimeMaterials.hpp"
#include "KromSceneManager.hpp"
#include "KromSurfaces.hpp"
#ifdef KROM_WITH_2D
#include "Krom2DSetup.hpp"
#endif
#include "core/AtomicTextFile.hpp"
#include "core/PathUtf8.hpp"

#include "addons/script/ScriptList.hpp"
#include "addons/script/ScriptSerialization.hpp"
#include "addons/script/ScriptTriggers.hpp"
#include "collision/SceneQueries.hpp"
#include "addons/animation/AnimationComponents.hpp"
#include "addons/animation/AnimationSystem.hpp"
#include "addons/animation/SkinningSystem.hpp"
#include "addons/camera/CameraComponents.hpp"
#include "addons/camera/CameraSerialization.hpp"
#include "addons/camera/CameraViewBuilder.hpp"
#include "addons/forward/ForwardFeature.hpp"
#include "addons/forward/ForwardTonemapJson.hpp"
#include "addons/script/ScriptColorGrading.hpp"
#include "addons/gtao/GtaoFeature.hpp"
#include "addons/contact_shadow/ContactShadowFeature.hpp"
#include "addons/surface_cache/SurfaceCacheFeature.hpp"
#include "addons/radiance_cascades/RadianceCascadesFeature.hpp"
#include "addons/ssr/SsrFeature.hpp"
#include "addons/probes/ProbeBake.hpp"
#include "addons/probes/ProbeComponents.hpp"
#include "addons/probes/ProbeFeature.hpp"
#include "addons/probes/ProbeSerialization.hpp"
#include "addons/postprocess/PostProcessBlend.hpp"
#include "addons/postprocess/PostProcessSerialization.hpp"
#include "addons/lighting/LightingComponents.hpp"
#include "addons/lighting/LightingFeature.hpp"
#include "addons/lighting/LightingSerialization.hpp"
#include "addons/mesh_renderer/MeshAssetSceneBindings.hpp"
#include "addons/mesh_renderer/MeshBounds.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "addons/mesh_renderer/MeshRendererFeature.hpp"
#include "addons/mesh_renderer/MeshRendererSerialization.hpp"
#include "addons/lit/LitMaterial.hpp"
#include "renderer/MaterialGraphBinding.hpp"
#include "addons/pbr/PbrInstanceBuilder.hpp"
#include "addons/pbr/PbrMasterMaterial.hpp"
#include "addons/prefab/Prefab.hpp"
#include "addons/prefab/PrefabSerialization.hpp"
#include "addons/shadow/ShadowFeature.hpp"
#include "addons/unlit/UnlitMaterial.hpp"
#include "assets/AssetPipeline.hpp"
#include "assets/AssetRegistry.hpp"
#include "assets/MeshTangents.hpp"
#include "assets/VertexLayoutBridge.hpp"
#include "core/Debug.hpp"
#include "core/FixedTimestep.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include "events/EventBus.hpp"
#include "platform/StdTiming.hpp"
#include "renderer/MaterialDomain.hpp"
#include "renderer/MaterialSystem.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderConstantBufferReflection.hpp"
#include "renderer/PlatformRenderLoop.hpp"
#include "jobs/JobSystem.hpp"
#include "renderer/runtime/MaterialRuntimeBridge.hpp"
#include "scene/BoundsSystem.hpp"
#include "scene/TransformSystem.hpp"

#ifdef KROM_HAS_GAME_SCRIPTS
extern "C" void KromRegisterGameScripts(engine::script::ScriptRegistry& registry);
#endif

#if defined(KROM_APP_USE_WEB_PLATFORM)
#include "src/platform/web/WebPlatform.hpp"
#include "addons/web_renderer/Scene.hpp"
#elif defined(KROM_APP_USE_WIN32_PLATFORM)
#include "platform/Win32Platform.hpp"
#elif defined(KROM_APP_USE_GLFW_PLATFORM)
#include "platform/GLFWPlatform.hpp"
#else
#error Krom wrapper requires KROM_APP_USE_WIN32_PLATFORM or KROM_APP_USE_GLFW_PLATFORM.
#endif


#include "serialization/SceneSerializer.hpp"

// KROM_WRAPPER_HAS_GLTF steuert nur noch die Importer-Registrierung,
// nicht mehr die Lade-Logik. CreateEntityFromAsset ist format-agnostisch.
#ifndef KROM_WRAPPER_HAS_GLTF
#define KROM_WRAPPER_HAS_GLTF 0
#endif

#if KROM_WRAPPER_HAS_GLTF
#include "addons/gltf/GltfImporter.hpp"
#endif

// Physik-Komponenten/-Serialisierung (engine_physics_data) sind immer da —
// Szenen und Prefabs koennen sie enthalten. Nur die Simulation (Jolt) haengt
// an KROM_WITH_PHYSICS.
#include "addons/physics/PhysicsComponents.hpp"
#include "addons/physics/PhysicsSerialization.hpp"
#include "addons/audio/AudioComponents.hpp"
#include "addons/audio/AudioSerialization.hpp"

#ifndef KROM_WRAPPER_HAS_PHYSICS
#define KROM_WRAPPER_HAS_PHYSICS 0
#endif

// Bildschirmtext (engine_text) ist immer dabei; ohne Schrift bleibt er stumm.
#include "addons/text/TextRenderer.hpp"
#include "addons/script/ITextService.hpp"

// Particles: components, serialization and CPU simulation are always present
// (engine_particles_data). Drawing them needs engine_particles (KROM_WITH_PARTICLES).
#include "addons/particles/ParticleComponents.hpp"
#include "addons/particles/ParticleScriptService.hpp"
#include "addons/particles/ParticleSerialization.hpp"
#include "addons/particles/ParticleSystem.hpp"
#include "addons/ui/UiLayoutComponent.hpp"
#ifdef KROM_WRAPPER_HAS_UI
#include "addons/ui/UiRenderer.hpp"
#endif
#ifdef KROM_WRAPPER_HAS_PARTICLES
#include "addons/particles/ParticleView.hpp"
#endif

// Audio-Wiedergabe (miniaudio) — nur wenn mit KROM_WITH_AUDIO gebaut.
#ifndef KROM_WRAPPER_HAS_AUDIO
#define KROM_WRAPPER_HAS_AUDIO 0
#endif

#if KROM_WRAPPER_HAS_AUDIO
#include "addons/audio/AudioSystem.hpp"
#endif
#if KROM_WRAPPER_HAS_PHYSICS
#include "addons/physics/PhysicsWorld.hpp"
#endif
#include "addons/gameplay/GameSimulation.hpp"

#include <cstdlib>
#include <cfloat>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <fstream>
#include <future>
#include <string_view>
#include <thread>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using engine::PathFromUtf8;
using engine::PathToUtf8;
using engine::PathToGenericUtf8;

namespace Krom {
#ifdef KROM_APP_USE_WEB_PLATFORM
namespace internal { void PollWebScenes(const SceneContext& ctx); }
#endif

namespace {

using internal::SurfaceRecord;
using internal::GenerateMissingNormals;

// =============================================================================

using internal::kRuntimeBloomIntensity;

struct State
{
    GraphicsConfig config{};
    engine::ProjectSettings projectSettings;
    std::filesystem::path assetRoot;
    std::filesystem::path engineAssetRoot; // builtin Engine-Shader/Assets neben der EXE

    engine::renderer::DeviceFactory::Registry deviceFactoryRegistry;
    engine::events::EventBus eventBus;
    std::unique_ptr<engine::platform::IPlatform> platform;
    // Worker pool of the engine. Declared before everything that uses it (renderer,
    // asset pipeline, game simulation) so that it is destroyed after them.
    engine::jobs::JobSystem jobSystem;
    engine::renderer::PlatformRenderLoop renderLoop;
    // Render options and the add-on settings they drive (KromRenderSettings.hpp).
    internal::RenderSettingsState render;
    engine::assets::AssetRegistry assetRegistry;
    std::unique_ptr<engine::assets::AssetPipeline> assetPipeline;
    engine::renderer::MaterialSystem materialSystem;
    engine::ecs::ComponentMetaRegistry componentRegistry;
    std::unique_ptr<engine::ecs::World> world;
    engine::TransformSystem transformSystem;
    engine::BoundsSystem boundsSystem;
    engine::platform::StdTiming timing;
    engine::addons::camera::CameraBuildOptions cameraOptions{};
    engine::renderer::EnvironmentHandle activeEnvironment = engine::renderer::EnvironmentHandle::Invalid();
    std::unique_ptr<engine::addons::animation::AnimationSystem> animationSystem;
    std::unique_ptr<engine::addons::animation::SkinningSystem> skinningSystem;

    InitFn initCallback;
    TickFn tickCallback;

    bool componentsRegistered = false;
    bool featuresRegistered = false;
    bool initialized = false;
    bool running = false;
    bool forwardPlusActive = false;

    // Scenes, persistent entities and the project scene order (KromSceneManager.hpp).
    internal::SceneManagerState               sceneManager;
    std::unordered_map<uint32_t, std::string> texturePaths;
    std::unordered_map<uint64_t, LPMATERIAL>  runtimeMaterialCache;
    std::unordered_map<uint32_t, SurfaceRecord> surfaces;
    uint32_t                                  nextSurfaceId = 1u;
    // Script prefab spawns, keyed by the resolved file path (UTF-8). Holds registry
    // handles: cleared with the registry contents (Shutdown) and on SetAssetRoot.
    internal::PrefabCache                     prefabCache;
    std::filesystem::path                     projectRoot;
    std::filesystem::path                     runtimeStatePath;
    float                                     runtimeStateWriteTimer = 0.0f;
    bool                                      editorLiveStateEnabled = false;

    // Ebene 3 — Systeme und Scripts
    std::vector<std::function<void(engine::ecs::World&, float)>> userSystems;
    engine::script::ScriptRegistry                               scriptAddonRegistry;
    // Spielschleife ohne Rendering (Scripts, Events, Trigger, Physik, Audio,
    // Partikel, Spielzeit, Bildschirmtext) — dieselbe wie bei Play im Editor.
    engine::gameplay::GameSimulation                             game;
    bool                                                         textConfigured = false;
#ifdef KROM_WRAPPER_HAS_PARTICLES
    engine::particles::ParticleView                              particleView;
    bool                                                         particleLoaderConfigured = false;
#endif
#ifdef KROM_WRAPPER_HAS_UI
    engine::addons::ui::UiRenderer                               uiRenderer;
#endif
    // Size of the last rendered frame (2D: window pixels to virtual pixels).
    uint32_t                                                     lastViewportWidth = 0u;
    uint32_t                                                     lastViewportHeight = 0u;
};

State& Get()
{
    static State state;
    return state;
}

// Engine shader root: "shaders" next to the running EXE, otherwise "shaders"
// relative to the current working directory.
static std::filesystem::path ResolveEngineAssetRootOnDisk()
{
#if defined(_WIN32)
    wchar_t exeBuf[260]{};
    if (::GetModuleFileNameW(nullptr, exeBuf, 260) > 0)
    {
        const auto exeDir = std::filesystem::path(exeBuf).parent_path();
        if (auto p = exeDir / "shaders"; std::filesystem::is_directory(p))
            return p;
    }
#endif
    if (auto p = std::filesystem::current_path() / "shaders"; std::filesystem::is_directory(p))
        return p;
    return {};
}

engine::renderer::DeviceFactory::BackendType ToBackend(int backend) noexcept
{
    using BackendType = engine::renderer::DeviceFactory::BackendType;
    switch (backend)
    {
    case Renderer::WebGPU: return BackendType::WebGPU;
    case Renderer::DX11: return BackendType::DirectX11;
    case Renderer::DX12: return BackendType::DirectX12;
    case Renderer::Vulkan: return BackendType::Vulkan;
    default: return BackendType::Vulkan;
    }
}

const char* BackendName(engine::renderer::DeviceFactory::BackendType backend) noexcept
{
    using BackendType = engine::renderer::DeviceFactory::BackendType;
    switch (backend)
    {
    case BackendType::DirectX11: return "DirectX11";
    case BackendType::DirectX12: return "DirectX12";
    case BackendType::WebGPU: return "WebGPU";
    case BackendType::Vulkan: return "Vulkan";
    default: return "Unknown";
    }
}

float ComputeImportedModelRadius(const engine::assets::ImportedAssetBundle& bundle,
                                 const engine::math::Vec3& center) noexcept
{
    using namespace engine;
    float radiusSq = 0.0f;
    bool hasPosition = false;

    std::vector<math::Mat4> nodeWorld(bundle.nodes.size(), math::Mat4::Identity());
    std::vector<uint8_t> nodeWorldReady(bundle.nodes.size(), 0u);
    auto resolveNodeWorld = [&](auto&& self, size_t i) -> const math::Mat4& {
        if (nodeWorldReady[i] != 0u)
            return nodeWorld[i];
        const assets::ImportedSceneNode& node = bundle.nodes[i];
        const math::Mat4 local = math::Mat4::TRS(node.translation, node.rotation, node.scale);
        if (node.parentIndex >= 0 && static_cast<size_t>(node.parentIndex) < nodeWorld.size())
            nodeWorld[i] = self(self, static_cast<size_t>(node.parentIndex)) * local;
        else
            nodeWorld[i] = local;
        nodeWorldReady[i] = 1u;
        return nodeWorld[i];
    };
    for (size_t i = 0; i < bundle.nodes.size(); ++i)
        resolveNodeWorld(resolveNodeWorld, i);

    const auto include = [&](const math::Vec3& p) {
        hasPosition = true;
        radiusSq = std::max(radiusSq, (p - center).LengthSq());
    };

    if (!bundle.nodes.empty())
    {
        for (size_t ni = 0; ni < bundle.nodes.size(); ++ni)
        {
            const assets::ImportedSceneNode& node = bundle.nodes[ni];
            if (node.meshIndex < 0 || static_cast<size_t>(node.meshIndex) >= bundle.meshes.size())
                continue;
            const assets::MeshAsset& mesh = bundle.meshes[static_cast<size_t>(node.meshIndex)];
            for (const assets::SubMeshData& sm : mesh.submeshes)
                for (size_t pi = 0; pi + 2 < sm.positions.size(); pi += 3)
                    include(nodeWorld[ni].TransformPoint({sm.positions[pi], sm.positions[pi + 1], sm.positions[pi + 2]}));
        }
    }
    else
    {
        for (const assets::MeshAsset& mesh : bundle.meshes)
            for (const assets::SubMeshData& sm : mesh.submeshes)
                for (size_t pi = 0; pi + 2 < sm.positions.size(); pi += 3)
                    include({sm.positions[pi], sm.positions[pi + 1], sm.positions[pi + 2]});
    }

    return hasPosition ? std::max(std::sqrt(radiusSq), 0.1f) : 1.0f;
}

internal::RuntimeMaterialContext MakeMaterialContext(State& state)
{
    return internal::RuntimeMaterialContext{
        state.assetRegistry, state.assetPipeline.get(), state.materialSystem,
        state.renderLoop.GetRenderSystem(), state.world.get(), state.assetRoot, state.engineAssetRoot,
        state.runtimeMaterialCache, state.texturePaths,
        state.config.enableForwardPlus};
}

internal::SurfaceContext MakeSurfaceContext(State& state)
{
    return internal::SurfaceContext{state.surfaces, state.nextSurfaceId, state.assetRegistry, state.world.get()};
}

internal::SceneContext MakeSceneContext(State& state)
{
    return internal::SceneContext{
        state.sceneManager, state.world.get(), state.assetPipeline.get(), state.assetRegistry,
        state.transformSystem, state.boundsSystem, state.eventBus, state.scriptAddonRegistry, state.game,
        state.assetRoot, state.projectSettings, state.editorLiveStateEnabled, state.render,
        state.cameraOptions, state.activeEnvironment, state.renderLoop.GetRenderSystem(),
        MakeMaterialContext(state)};
}

internal::EntityContext MakeEntityContext(State& state)
{
    return internal::EntityContext{state.world.get(), state.transformSystem, state.boundsSystem};
}

internal::RenderApiContext MakeRenderApiContext(State& state)
{
    return internal::RenderApiContext{
        state.initialized, state.world.get(), state.assetPipeline.get(), state.renderLoop.GetRenderSystem(),
        state.materialSystem, state.transformSystem, state.timing, state.jobSystem, state.cameraOptions,
        state.render, state.activeEnvironment};
}

internal::PrefabSpawnContext MakePrefabSpawnContext(State& state)
{
    return internal::PrefabSpawnContext{
        state.world.get(), state.assetPipeline.get(), state.assetRegistry, state.assetRoot,
        state.scriptAddonRegistry, state.prefabCache, MakeMaterialContext(state)};
}

internal::ProjectStateContext MakeProjectStateContext(State& state)
{
    return internal::ProjectStateContext{
        state.world.get(), state.projectSettings, state.render, state.game, state.sceneManager,
        state.scriptAddonRegistry, state.assetRoot, state.projectRoot, state.runtimeStatePath,
        state.runtimeStateWriteTimer, state.editorLiveStateEnabled};
}

internal::EngineSetupContext MakeEngineSetupContext(State& state)
{
    return internal::EngineSetupContext{
        state.config, state.render, state.renderLoop.GetRenderSystem(), state.assetRoot, state.projectSettings,
        state.editorLiveStateEnabled, state.featuresRegistered, state.forwardPlusActive};
}

// IScriptContext::GetRenderSettings(): the same values as the Set*/Get* functions of krom.h.
class WrapperRenderSettingsService final : public engine::script::IRenderSettingsService
{
public:
    explicit WrapperRenderSettingsService(State& state) noexcept : m_state(state) {}

    engine::script::RenderSettings Get() const override { return internal::GetScriptRenderSettings(m_state.render); }
    void Set(const engine::script::RenderSettings& in) override { internal::SetScriptRenderSettings(m_state.render, in); }

    // Also remembered on this computer, like Krom::SetQualityLevel.
    void SetQualityLevel(engine::script::QualityLevel level) override { Krom::SetQualityLevel(level); }
    // Includes the GI, which the script block does not carry (script ABI).
    [[nodiscard]] engine::script::QualityLevel GetQualityLevel() const override { return Krom::GetQualityLevel(); }

private:
    State& m_state;
};

// =============================================================================

void EnsureAnimationSystems(State& state)
{
    if (!state.animationSystem)
        state.animationSystem = std::make_unique<engine::addons::animation::AnimationSystem>(state.assetRegistry);
    if (state.assetPipeline &&
        state.animationSystem->Controllers().AssetRoot() != state.assetPipeline->GetAssetRoot())
        state.animationSystem->SetAssetSources(state.assetPipeline->GetAssetRoot(), [&state](const std::string& clipPath) {
            return engine::addons::mesh_renderer::ImportModelAnimationAssets(*state.assetPipeline, state.assetRegistry, clipPath);
        });
    if (!state.skinningSystem)
    {
        if (engine::renderer::IDevice* device = state.renderLoop.GetRenderSystem().GetDevice())
            state.skinningSystem = std::make_unique<engine::addons::animation::SkinningSystem>(
                *device, &state.assetRegistry);
    }
}

internal::AssetContext MakeAssetContext(State& state)
{
    return internal::AssetContext{
        state.initialized, state.world.get(), state.assetPipeline.get(), state.assetRegistry,
        state.transformSystem, state.boundsSystem, state.scriptAddonRegistry,
        [] { EnsureAnimationSystems(Get()); },
        MakeMaterialContext(state)};
}

internal::WarmupContext MakeWarmupContext(State& state)
{
    return internal::WarmupContext{
        state.initialized, state.transformSystem, state.boundsSystem,
        MakePrefabSpawnContext(state), MakeAssetContext(state)};
}

bool InitializePlatform(State& state)
{
#if defined(KROM_APP_USE_WEB_PLATFORM)
    state.platform = std::make_unique<engine::platform::WebPlatform>();
#elif defined(KROM_APP_USE_WIN32_PLATFORM)
    state.platform = std::make_unique<engine::platform::win32::Win32Platform>();
#elif defined(KROM_APP_USE_GLFW_PLATFORM)
    state.platform = std::make_unique<engine::platform::GLFWPlatform>();
#endif
    return state.platform && state.platform->Initialize();
}

bool InitializeRenderLoop(State& state)
{
    using BackendType = engine::renderer::DeviceFactory::BackendType;
    const BackendType backend = ToBackend(state.config.backend);

    if (!state.deviceFactoryRegistry.IsRegistered(backend))
    {
        engine::Debug::LogError("krom.h: backend '%s' is not registered", BackendName(backend));
        return false;
    }

    const auto adapters = state.deviceFactoryRegistry.EnumerateAdapters(backend);
    if (adapters.empty())
    {
        engine::Debug::LogError("krom.h: backend '%s' reported no adapters", BackendName(backend));
        return false;
    }

    engine::platform::WindowDesc windowDesc{};
    windowDesc.title = state.config.title;
    windowDesc.width = state.config.width;
    windowDesc.height = state.config.height;
    // Open on the monitor the game is started on (under the mouse cursor). With
    // the system resolution the window takes that monitor's size; a framed
    // window is fitted into its work area by the platform.
    engine::platform::MonitorRect startupMonitor{};
    if (state.platform->GetStartupMonitor(startupMonitor))
    {
        windowDesc.monitor = startupMonitor;
        if (state.config.useSystemResolution)
        {
            windowDesc.width = startupMonitor.width;
            windowDesc.height = startupMonitor.height;
        }
    }
    windowDesc.windowMode = state.config.windowMode;
    windowDesc.resizable = state.config.resizable;
    windowDesc.visible = state.config.visible;
    windowDesc.presentMode = state.config.presentMode;

    // Diagnostics without code changes: KROM_DEBUG_LAYER=1 turns on the backend
    // validation (Vulkan layers, DX11 debug device); KROM_MSAA=<n> sets the start MSAA.
    if (const char* debugLayer = std::getenv("KROM_DEBUG_LAYER"); debugLayer && debugLayer[0] == '1')
        state.config.enableDebugLayer = true;
    internal::ApplyRenderEnvironmentOverrides(state.render);

    engine::renderer::IDevice::DeviceDesc deviceDesc{};
    deviceDesc.enableDebugLayer = state.config.enableDebugLayer;
    deviceDesc.adapterIndex = engine::renderer::DeviceFactory::FindBestAdapter(adapters);
    deviceDesc.appName = state.config.title;

    return state.renderLoop.Initialize(backend, *state.platform, windowDesc, &state.eventBus, deviceDesc);
}

bool InitializeAssetPipeline(State& state)
{
    // Asset-Root ist optional — wird erst benoetigt wenn ein Asset geladen wird.
    // Fehlt sie beim ersten Ladeversuch, gibt LoadMesh/LoadTexture usw. einen
    // Fehler aus. Hier kein hartes Abbrechen mehr.

    if (state.engineAssetRoot.empty())
        state.engineAssetRoot = ResolveEngineAssetRootOnDisk();

    state.renderLoop.GetRenderSystem().SetAssetRegistry(&state.assetRegistry);
    state.assetPipeline = std::make_unique<engine::assets::AssetPipeline>(
        state.assetRegistry,
        state.renderLoop.GetRenderSystem().GetDevice());
    state.assetPipeline->SetJobSystem(&state.jobSystem);
    engine::mesh_renderer::ConfigureAssetPipeline(*state.assetPipeline);
#if KROM_WRAPPER_HAS_GLTF
    state.assetPipeline->RegisterMeshImporter(
        std::make_unique<engine::addons::gltf::GltfImporter>());
#endif
    state.assetPipeline->SetAssetRoot(state.assetRoot);
    // Standalone games load their project before Graphics creates the pipeline.
#ifndef KROM_APP_USE_WEB_PLATFORM
    state.assetPipeline->SetExportRoot({},state.projectSettings.gpuTextures);
#endif
    // Prefab loading resolves model skeletons/animations and relative paths with it.
    engine::addons::prefab::SetPrefabAssetPipeline(state.assetPipeline.get());
    return true;
}

bool EnsureInitialized()
{
    State& state = Get();
    if (state.initialized)
        return true;

    internal::RegisterEngineComponents(state.componentRegistry, state.componentsRegistered);
    state.world = std::make_unique<engine::ecs::World>(state.componentRegistry);
    state.cameraOptions.ambientColor = state.config.ambientColor;
    state.cameraOptions.ambientIntensity = state.config.ambientIntensity;
#ifdef KROM_HAS_GAME_SCRIPTS
    KromRegisterGameScripts(state.scriptAddonRegistry);
    engine::Debug::Log("krom.h: Projekt-Scripts registriert.");
#endif

    if (!InitializePlatform(state))
    {
        engine::Debug::LogError("krom.h: platform initialization failed");
        return false;
    }
#ifndef KROM_APP_USE_WEB_PLATFORM
    if (!internal::RegisterEngineFeatures(MakeEngineSetupContext(state)))
        return false;
    // The pool starts before its first user and is handed to the renderer.
    state.jobSystem.Initialize();
#else
    auto &renderer = state.renderLoop.GetRenderSystem();
    if (!renderer.RegisterFeature(kromgpu::CreateWebRenderer([&state, &renderer] {
        return kromgpu::SceneInputs{*renderer.GetDevice(), *renderer.GetSwapchain(), *state.world,
            *state.assetPipeline, state.assetRegistry, internal::SpriteView2D(), state.game.Ui(), state.game.Text(),
            state.sceneManager.environmentAsset, state.sceneManager.environmentRevision,
            *state.render.tonemapSettings, state.projectSettings.rendering};
    }))) return false;
#endif
    state.renderLoop.GetRenderSystem().SetJobSystem(&state.jobSystem);
    if (!InitializeRenderLoop(state))
    {
        engine::Debug::LogError("krom.h: render loop initialization failed");
        return false;
    }
    if (!InitializeAssetPipeline(state))
        return false;
#ifndef KROM_APP_USE_WEB_PLATFORM
    if (!internal::InitializeTonemapMaterial(MakeMaterialContext(state), state.assetRoot,
                                             state.renderLoop.GetRenderSystem(), state.materialSystem))
        return false;

#endif
    state.initialized = true;
    state.running = true;
    return true;
}

} // namespace

#ifdef KROM_WITH_2D
internal::Wrapper2DContext internal::Get2DContext()
{
    State& state = Get();
    internal::Wrapper2DContext ctx;
    ctx.world = state.world.get();
    ctx.assetPipeline = &state.assetPipeline;
    ctx.assetRegistry = &state.assetRegistry;
    ctx.viewportWidth = state.lastViewportWidth > 0u ? state.lastViewportWidth : state.config.width;
    ctx.viewportHeight = state.lastViewportHeight > 0u ? state.lastViewportHeight : state.config.height;
    ctx.text = &state.game.Text();
    ctx.physics = state.game.PhysicsService();
    return ctx;
}
#endif

engine::assets::AssetRegistry& internal::GetWrapperAssetRegistry()
{
    return Get().assetRegistry;
}

size_t internal::GetWrapperSceneRootCount(LPSCENE scene)
{
    const auto& scenes = Get().sceneManager.scenes;
    const auto it = scenes.find(scene.id);
    return it != scenes.end() ? it->second.rootEntities.size() : 0u;
}

size_t internal::GetWrapperPersistentEntityCount()
{
    return Get().sceneManager.persistentEntityIds.size();
}

// =========================================================================
// Ebene 2 + 3 — Component-Zugriff, Systeme, Scripts
// =========================================================================

engine::ecs::ComponentMetaRegistry& GetComponentRegistry()
{
    return Get().componentRegistry;
}

engine::ecs::World& GetWorld()
{
    State& state = Get();
    assert(state.world && "Krom::GetWorld() erfordert vorherigen Graphics3D()-Aufruf");
    return *state.world;
}

engine::jobs::JobSystem& GetJobSystem()
{
    return Get().jobSystem;
}

void RegisterSystem(SystemFn fn)
{
    Get().userSystems.push_back(std::move(fn));
}

void SetTimeScale(float scale)
{
    Get().game.Clock().timeScale = (scale > 0.f) ? std::min(scale, 100.f) : 0.f;   // auch NaN → 0
}

float GetTimeScale()
{
    return Get().game.Clock().timeScale;
}

void SetPhysicsInterpolation(bool enabled)
{
    Get().game.Clock().physicsInterpolation = enabled;
}

bool GetPhysicsInterpolation()
{
    return Get().game.Clock().physicsInterpolation;
}

engine::script::ScriptRegistry& GetScriptRegistry()
{
    return Get().scriptAddonRegistry;
}

// =========================================================================

void SetShaderCacheDir(const std::filesystem::path& path)
{
    engine::renderer::ShaderCompiler::SetCacheDirectory(path);
}

void SetAssetRoot(const std::filesystem::path& path)
{
    State& state = Get();
    state.assetRoot = path;
    state.prefabCache.clear();   // relative asset paths of the cached prefabs refer to the old root
    state.game.SetAssetRoot(path);
#ifndef KROM_NO_PROBES
    if (state.render.probeRuntime)
        state.render.probeRuntime->SetAssetRoot(PathToUtf8(path));
#endif
    if (state.assetPipeline)
    {
        state.assetPipeline->SetAssetRoot(path);
#ifndef KROM_APP_USE_WEB_PLATFORM
        state.assetPipeline->SetExportRoot({},state.projectSettings.gpuTextures);
#endif
    }

    // Cache-Verzeichnis neben das Asset-Root legen, damit Editor und
    // Wrapper mit demselben Asset-Verzeichnis denselben Cache teilen.
    const auto abs = std::filesystem::weakly_canonical(std::filesystem::absolute(path));
    engine::renderer::ShaderCompiler::SetCacheDirectory(abs.parent_path() / "shader_artifacts");
}

const std::filesystem::path& GetAssetRoot()
{
    return Get().assetRoot;
}

bool LoadProject(const char* projectFilePath)
{
    return internal::ReadProjectFile(MakeProjectStateContext(Get()), projectFilePath);
}

void ApplyProjectGraphicsSettings(GraphicsConfig& config)
{
    internal::ApplyProjectGraphicsSettings(Get().projectSettings, config);
}

void SetEditorLiveStateEnabled(bool enabled)
{
    internal::SetEditorLiveStateEnabled(MakeProjectStateContext(Get()), enabled);
}

bool EditorLiveStateEnabled()
{
    return Get().editorLiveStateEnabled;
}

int DefaultRenderer() noexcept
{
#if defined(KROM_APP_USE_WEB_PLATFORM)
    return Renderer::WebGPU;
#elif defined(KROM_APP_BACKEND_DX11)
    return Renderer::DX11;
#elif defined(KROM_APP_BACKEND_VULKAN)
    return Renderer::Vulkan;
#else
    return Renderer::Vulkan;
#endif
}

const char* RendererName(int backend) noexcept
{
    switch (backend)
    {
    case Renderer::DX11: return "DX11";
    case Renderer::DX12: return "DX12";
    case Renderer::WebGPU: return "WebGPU";
    case Renderer::Vulkan: return "Vulkan";
    default: return "Unknown";
    }
}

bool IsRendererAvailable(int backend)
{
    return Get().deviceFactoryRegistry.IsAvailable(ToBackend(backend));
}

std::vector<AdapterInfo> EnumerateAdapters(int backend)
{
    const auto raw = Get().deviceFactoryRegistry.EnumerateAdapters(ToBackend(backend));
    std::vector<AdapterInfo> result;
    result.reserve(raw.size());
    for (const auto& a : raw)
        result.push_back({a.index, a.name, a.dedicatedVRAM, a.isDiscrete, a.featureLevel});
    return result;
}

void SetConfig(const GraphicsConfig& config)
{
    Get().config = config;
}

bool Graphics(const GraphicsConfig& config)
{
    SetConfig(config);
    return EnsureInitialized();
}

bool Graphics(int backend,
              int width,
              int height,
              const char* title,
              float clearR,
              float clearG,
              float clearB,
              bool resizable)
{
    GraphicsConfig config{};
    config.backend = backend;
    config.width = static_cast<uint32_t>(width);
    config.height = static_cast<uint32_t>(height);
    config.title = title ? title : "KROM";
    config.clearColor = {clearR, clearG, clearB, 1.0f};
    config.resizable = resizable;
    return Graphics(config);
}

bool Graphics(int width,
              int height,
              const char* title,
              float clearR,
              float clearG,
              float clearB,
              bool resizable)
{
    return Graphics(DefaultRenderer(), width, height, title, clearR, clearG, clearB, resizable);
}

void OnInit(InitFn fn)
{
    Get().initCallback = std::move(fn);
}

void OnUpdate(TickFn fn)
{
    Get().tickCallback = std::move(fn);
}

// What a game may see: nothing while a UI menu is open.
static const engine::platform::IInput* GameInput()
{
    if (const engine::platform::IInput* input = Get().game.Menu().GameInput())
        return input;
    return Get().renderLoop.GetInput();
}

bool KeyDown(Key key)
{
    if (const engine::platform::IInput* input = GameInput())
        return input->KeyDown(key);
    return false;
}

bool KeyHit(Key key)
{
    if (const engine::platform::IInput* input = GameInput())
        return input->KeyHit(key);
    return false;
}

bool MouseButtonDown(MouseButton button)
{
    if (const engine::platform::IInput* input = GameInput())
        return input->MouseButtonDown(button);
    return false;
}

bool MouseButtonHit(MouseButton button)
{
    if (const engine::platform::IInput* input = GameInput())
        return input->MouseButtonHit(button);
    return false;
}

bool MouseButtonReleased(MouseButton button)
{
    if (const engine::platform::IInput* input = GameInput())
        return input->MouseButtonReleased(button);
    return false;
}

int MouseX()
{
    if (const engine::platform::IInput* input = GameInput())
        return input->MouseX();
    return 0;
}

int MouseY()
{
    if (const engine::platform::IInput* input = GameInput())
        return input->MouseY();
    return 0;
}

int MouseDeltaX()
{
    if (const engine::platform::IInput* input = GameInput())
        return input->MouseDeltaX();
    return 0;
}

int MouseDeltaY()
{
    if (const engine::platform::IInput* input = GameInput())
        return input->MouseDeltaY();
    return 0;
}

float MouseScrollDelta()
{
    if (const engine::platform::IInput* input = GameInput())
        return input->MouseScrollDelta();
    return 0.0f;
}

void Quit()
{
    State& state = Get();
    state.running = false;
    if (engine::platform::IWindow* window = state.renderLoop.GetWindow())
        window->RequestClose();
}

bool AppRunning()
{
    State& state = Get();
    return state.running && !state.renderLoop.ShouldExit();
}

// =============================================================================
// Entities (KromEntityApi.cpp)
// =============================================================================

LPENTITY CreateEntity(const char* name)
{
    return internal::CreateEntity(Get().world.get(), name);
}

bool IsAlive(LPENTITY entity)
{
    return internal::IsAlive(Get().world.get(), entity);
}

// Stays here: it also clears scene-manager and surface state of the entity.
bool DestroyEntity(LPENTITY entity)
{
    State& state = Get();
    if (!state.world || !state.world->IsAlive(entity))
        return false;

    // No transform/bounds update needed: dead ids are skipped, and the next regular
    // update rebuilds its sorted list through the world's structure version.
    internal::ForgetDestroyedEntities(state.sceneManager, *state.world, entity);
    std::erase_if(state.surfaces, [&](const auto& item) {
        return item.second.entity == entity;
    });
    internal::DestroyEntityRecursive(*state.world, entity);
    return true;
}

bool SetName(LPENTITY entity, const char* name)
{
    return internal::SetName(Get().world.get(), entity, name);
}

const char* GetName(LPENTITY entity)
{
    return internal::GetName(Get().world.get(), entity);
}

bool SetLayer(LPENTITY entity, uint32_t layerMask)
{
    return internal::SetLayer(Get().world.get(), entity, layerMask);
}

bool SetLayerRecursive(LPENTITY rootEntity, uint32_t layerMask)
{
    return internal::SetLayerRecursive(Get().world.get(), rootEntity, layerMask);
}

uint32_t GetLayer(LPENTITY entity)
{
    return internal::GetLayer(Get().world.get(), entity);
}

bool SetCameraLayers(LPENTITY camera, uint32_t cullingMask)
{
    return internal::SetCameraLayers(Get().world.get(), camera, cullingMask);
}

uint32_t GetCameraLayers(LPENTITY camera)
{
    return internal::GetCameraLayers(Get().world.get(), camera);
}

bool SetTag(LPENTITY entity, const char* tag)
{
    return internal::SetTag(Get().world.get(), entity, tag);
}

const char* GetTag(LPENTITY entity)
{
    return internal::GetTag(Get().world.get(), entity);
}

LPENTITY FindEntityByTag(const char* tag)
{
    return internal::FindEntityByTag(Get().world.get(), tag);
}

LPENTITY FindChild(LPENTITY rootEntity, const char* name)
{
    return internal::FindChild(Get().world.get(), rootEntity, name);
}

int CountChildren(LPENTITY entity)
{
    return internal::CountChildren(Get().world.get(), entity);
}

LPENTITY GetChild(LPENTITY entity, int index)
{
    return internal::GetChild(Get().world.get(), entity, index);
}

bool SetVisible(LPENTITY entity, bool visible, bool recursive)
{
    return internal::SetVisible(Get().world.get(), entity, visible, recursive);
}

bool SetActive(LPENTITY entity, bool active, bool recursive)
{
    return internal::SetActive(Get().world.get(), entity, active, recursive);
}

bool SetParent(LPENTITY child, LPENTITY parent, bool keepWorldTransform)
{
    return internal::SetParent(MakeEntityContext(Get()), child, parent, keepWorldTransform);
}

bool Detach(LPENTITY child, bool keepWorldTransform)
{
    return internal::Detach(MakeEntityContext(Get()), child, keepWorldTransform);
}

bool SetPosition(LPENTITY entity, const engine::math::Vec3& position)
{
    return internal::SetPosition(Get().world.get(), entity, position);
}

bool SetPosition(LPENTITY entity, float x, float y, float z)
{
    return SetPosition(entity, engine::math::Vec3{x, y, z});
}

bool SetRotationEulerDeg(LPENTITY entity, float pitch, float yaw, float roll)
{
    return internal::SetRotationEulerDeg(Get().world.get(), entity, pitch, yaw, roll);
}

engine::math::Vec3 GetRotationEulerDeg(LPENTITY entity)
{
    return internal::GetRotationEulerDeg(Get().world.get(), entity);
}

bool SetScale(LPENTITY entity, const engine::math::Vec3& scale)
{
    return internal::SetScale(Get().world.get(), entity, scale);
}

bool SetScale(LPENTITY entity, float x, float y, float z)
{
    return SetScale(entity, engine::math::Vec3{x, y, z});
}

bool SetScale(LPENTITY entity, float uniformScale)
{
    return SetScale(entity, engine::math::Vec3{uniformScale, uniformScale, uniformScale});
}

bool MoveEntity(LPENTITY entity, float x, float y, float z)
{
    return internal::MoveEntity(Get().world.get(), entity, x, y, z);
}

bool TurnEntity(LPENTITY entity, float pitch, float yaw, float roll)
{
    return internal::TurnEntity(Get().world.get(), entity, pitch, yaw, roll);
}

bool GetWorldBounds(LPENTITY entity,
                    engine::math::Vec3& outCenter,
                    engine::math::Vec3& outExtents,
                    float& outBoundingSphere)
{
    return internal::GetWorldBounds(Get().world.get(), entity, outCenter, outExtents, outBoundingSphere);
}

bool LookAt(LPENTITY entity, const engine::math::Vec3& target, const engine::math::Vec3& up)
{
    return internal::LookAt(Get().world.get(), entity, target, up);
}

bool LookAt(LPENTITY entity, LPENTITY targetEntity, const engine::math::Vec3& up)
{
    return internal::LookAt(Get().world.get(), entity, targetEntity, up);
}

LPENTITY CreateCamera(const char* name,
                      const engine::math::Vec3& position,
                      float fovYDeg,
                      bool isMainCamera)
{
    return internal::CreateCamera(Get().world.get(), name, position, fovYDeg, isMainCamera);
}

LPENTITY CreateDirectionalLight(const char* name,
                                const engine::math::Vec3& position,
                                const engine::math::Vec3& eulerDeg,
                                const engine::math::Vec3& color,
                                float intensity)
{
    return internal::CreateDirectionalLight(Get().world.get(), name, position, eulerDeg, color, intensity);
}

LPENTITY CreatePointLight(const char* name,
                          const engine::math::Vec3& position,
                          const engine::math::Vec3& color,
                          float intensity,
                          float range)
{
    return internal::CreatePointLight(Get().world.get(), name, position, color, intensity, range);
}

LPENTITY CreateSpotLight(const char* name,
                         const engine::math::Vec3& position,
                         const engine::math::Vec3& eulerDeg,
                         const engine::math::Vec3& color,
                         float intensity,
                         float range,
                         float innerDeg,
                         float outerDeg)
{
    return internal::CreateSpotLight(Get().world.get(), name, position, eulerDeg, color, intensity, range, innerDeg, outerDeg);
}

LPENTITY CreateAreaLight(const char* name,
                         const engine::math::Vec3& position,
                         const engine::math::Vec3& eulerDeg,
                         const engine::math::Vec3& color,
                         float intensity,
                         float range,
                         float width,
                         float height)
{
    return internal::CreateAreaLight(Get().world.get(), name, position, eulerDeg, color, intensity, range, width, height);
}

// =============================================================================
// Assets: model import, loading, materials, assignment, procedural meshes
// (KromAssetApi.cpp)
// =============================================================================

LPENTITY CreateEntityFromAsset(const char* path, const char* name)
{
    return internal::CreateEntityFromAsset(MakeAssetContext(Get()), path, name);
}

bool PrintAssetTree(const char* path)
{
    return internal::PrintAssetTree(Get().assetPipeline.get(), path);
}

LPMESH LoadMesh(const char* path)
{
    State& state = Get();
    return internal::LoadMesh(state.assetPipeline.get(), state.assetRegistry, path);
}

LPTEXTURE LoadTexture(const char* path)
{
    State& state = Get();
    return internal::LoadTexture(state.assetPipeline.get(), state.texturePaths, path);
}

LPMATERIAL CreateTextureMaterial(const char* albedoTexturePath,
                                 int materialModel,
                                 engine::math::Vec4 baseColorFactor,
                                 float roughness,
                                 float metallic)
{
    return internal::CreateTextureMaterial(MakeAssetContext(Get()),
        albedoTexturePath, materialModel, baseColorFactor, roughness, metallic);
}

LPMATERIAL CreateTextureMaterial(LPTEXTURE texture,
                                 int materialModel,
                                 engine::math::Vec4 baseColorFactor,
                                 float roughness,
                                 float metallic)
{
    return internal::CreateTextureMaterial(MakeAssetContext(Get()),
        texture, materialModel, baseColorFactor, roughness, metallic);
}

LPMATERIAL LoadMaterial(const char* path)
{
    State& state = Get();
    return internal::LoadMaterial(state.assetPipeline.get(), state.assetRegistry, path);
}

bool SetMesh(LPENTITY entity, LPMESH mesh)
{
    return internal::SetMesh(MakeAssetContext(Get()), entity, mesh);
}

bool SetMaterial(LPENTITY entity, LPMATERIAL material)
{
    return internal::SetMaterial(MakeAssetContext(Get()), entity, material);
}

bool SetMaterialRecursive(LPENTITY rootEntity, LPMATERIAL material)
{
    return internal::SetMaterialRecursive(MakeAssetContext(Get()), rootEntity, material);
}

bool SetTexture(LPENTITY entity, const char* albedoTexturePath, int materialModel, bool recursive)
{
    return internal::SetTexture(MakeAssetContext(Get()), entity, albedoTexturePath, materialModel, recursive);
}

bool SetTexture(LPENTITY entity, LPTEXTURE texture, int materialModel, bool recursive)
{
    return internal::SetTexture(MakeAssetContext(Get()), entity, texture, materialModel, recursive);
}

bool SetPBR(LPENTITY entity, const PBR& materialDesc, bool recursive)
{
    return internal::SetPBR(MakeAssetContext(Get()), entity, materialDesc, recursive);
}

bool SetMeshFromAsset(LPENTITY entity, const char* path)
{
    return internal::SetMeshFromAsset(MakeAssetContext(Get()), entity, path);
}

bool SetMaterialFromAsset(LPENTITY entity, const char* path)
{
    return internal::SetMaterialFromAsset(MakeAssetContext(Get()), entity, path);
}

LPMESH CreateMeshAsset(const MeshData& meshData)
{
    return internal::CreateMeshAsset(MakeAssetContext(Get()), meshData);
}

LPENTITY CreateMeshEntity(const MeshData& meshData)
{
    return internal::CreateMeshEntity(MakeAssetContext(Get()), meshData);
}

LPENTITY CreateMesh(const char* name)
{
    return internal::CreateMesh(MakeAssetContext(Get()), name);
}

LPSURFACE CreateSurface(LPENTITY meshEntity)
{
    State& state = Get();
    if (!state.initialized)
        return NULL_SURFACE;
    return internal::CreateSurface(MakeSurfaceContext(state), meshEntity);
}

int AddVertex(LPSURFACE surface, float x, float y, float z, float u, float v)
{
    State& state = Get();
    return internal::AddVertex(MakeSurfaceContext(state), state.runtimeMaterialCache, surface, x, y, z, u, v);
}

int AddVertex(LPSURFACE surface, float x, float y, float z, float u, float v, float nx, float ny, float nz)
{
    const int index = Krom::AddVertex(surface, x, y, z, u, v);
    if (index >= 0)
        (void)Krom::VertexNormal(surface, index, nx, ny, nz);
    return index;
}

bool AddTriangle(LPSURFACE surface, int v0, int v1, int v2)
{
    State& state = Get();
    return internal::AddTriangle(MakeSurfaceContext(state), state.runtimeMaterialCache, surface, v0, v1, v2);
}

bool VertexNormal(LPSURFACE surface, int index, float nx, float ny, float nz)
{
    State& state = Get();
    return internal::VertexNormal(MakeSurfaceContext(state), state.runtimeMaterialCache, surface, index, nx, ny, nz);
}

bool VertexTexCoords(LPSURFACE surface, int index, float u, float v)
{
    State& state = Get();
    return internal::VertexTexCoords(MakeSurfaceContext(state), state.runtimeMaterialCache, surface, index, u, v);
}

int CountVertices(LPSURFACE surface)
{
    State& state = Get();
    return internal::CountVertices(MakeSurfaceContext(state), surface);
}

int CountTriangles(LPSURFACE surface)
{
    State& state = Get();
    return internal::CountTriangles(MakeSurfaceContext(state), surface);
}

LPMATERIAL CreateLitMaterial(const char* albedoTexturePath,
                              engine::math::Vec4 baseColorFactor,
                              float roughness,
                              float metallic)
{
    return internal::CreateLitMaterial(MakeAssetContext(Get()), albedoTexturePath, baseColorFactor, roughness, metallic);
}

engine::renderer::EnvironmentHandle CreateEnvironmentFromHDR(const char* path,
                                                             float intensity,
                                                             bool enableIBL)
{
    return internal::CreateEnvironmentFromHDR(MakeRenderApiContext(Get()), path, intensity, enableIBL);
}

void SetTonemapping(engine::renderer::addons::forward::TonemapOperator op, float exposureEv)
{
    internal::SetTonemapping(Get().render, op, exposureEv);
}

bool BakeReflectionProbe(LPENTITY entity, const char* sceneName)
{
    return internal::BakeReflectionProbe(MakeRenderApiContext(Get()), entity, sceneName);
}

bool SetPostProcessWeight(LPENTITY entity, float weight)
{
    return internal::SetPostProcessWeight(Get().world.get(), entity, weight);
}

float GetPostProcessWeight(LPENTITY entity)
{
    return internal::GetPostProcessWeight(Get().world.get(), entity);
}

void SetReflectionProbesEnabled(bool enabled) { internal::SetReflectionProbesEnabled(Get().render, enabled); }
void SetProbeDebugView(uint32_t view) { internal::SetProbeDebugView(Get().render, view); }
void SetSpecularOcclusion(bool enabled) { internal::SetSpecularOcclusion(Get().render, enabled); }
bool GetSpecularOcclusion() { return internal::GetSpecularOcclusion(Get().render); }

void SetGtaoEnabled(bool enabled) { internal::SetGtaoEnabled(Get().render, enabled); }
bool GetGtaoEnabled() { return internal::GetGtaoEnabled(Get().render); }
void SetSsrEnabled(bool enabled) { internal::SetSsrEnabled(Get().render, enabled); }
bool GetSsrEnabled() { return internal::GetSsrEnabled(Get().render); }
void SetContactShadowsEnabled(bool enabled) { internal::SetContactShadowsEnabled(Get().render, enabled); }
bool GetContactShadowsEnabled() { return internal::GetContactShadowsEnabled(Get().render); }
void SetGlobalIlluminationEnabled(bool enabled) { internal::SetGlobalIlluminationEnabled(Get().render, enabled); }
bool GetGlobalIlluminationEnabled() { return internal::GetGlobalIlluminationEnabled(Get().render); }

void SetShadowQuality(uint32_t sunResolution, uint32_t localResolution, uint8_t filter)
{
    internal::SetShadowQuality(Get().render, sunResolution, localResolution, filter);
}

void GetShadowQuality(uint32_t& sunResolution, uint32_t& localResolution, uint8_t& filter)
{
    internal::GetShadowQuality(Get().render, sunResolution, localResolution, filter);
}

void SetPostAA(engine::RenderPostAA mode) { internal::SetPostAA(Get().render, mode); }
engine::RenderPostAA GetPostAA() { return internal::GetPostAA(Get().render); }
void SetMsaa(uint32_t sampleCount) { internal::SetMsaa(Get().render, sampleCount); }
uint32_t GetMsaa() { return internal::GetMsaa(Get().render); }

void SetQualityLevel(engine::RenderQualityLevel level)
{
    State& state = Get();
    internal::SetQualityLevel(state.render, level, state.editorLiveStateEnabled, state.projectSettings.windowTitle);
}

engine::RenderQualityLevel GetQualityLevel() { return internal::GetQualityLevel(Get().render); }

void SetShading(const engine::renderer::addons::forward::ShadingSettings& settings)
{
    internal::SetShading(Get().render, settings);
}

engine::renderer::addons::forward::ShadingSettings GetShading() { return internal::GetShading(Get().render); }

engine::renderer::addons::forward::TonemapSettings GetTonemapping() { return internal::GetTonemapping(Get().render); }

void SetColorGrading(const engine::renderer::addons::forward::ColorGradingSettings& grading)
{
    internal::SetColorGrading(Get().render, grading);
}

engine::renderer::addons::forward::ColorGradingSettings GetColorGrading()
{
    return internal::GetColorGrading(Get().render);
}

void SetActiveEnvironment(engine::renderer::EnvironmentHandle environment)
{
    internal::SetActiveEnvironment(MakeRenderApiContext(Get()), environment);
}

void WarmUpShaders()
{
    internal::WarmUpShaders(MakeRenderApiContext(Get()));
}

void SetParallelShaderCompiles(bool enabled)
{
    internal::SetParallelShaderCompiles(MakeRenderApiContext(Get()), enabled);
}

bool ShaderCompilesPending()
{
    return internal::ShaderCompilesPending(MakeRenderApiContext(Get()));
}

int SpawnShaderWarmupAssets()
{
    return internal::SpawnShaderWarmupAssets(MakeWarmupContext(Get()));
}

int Run()
{
    State& state = Get();
    if (!EnsureInitialized())
        return -1;

    if (state.initCallback && !state.initCallback())
        return -2;

    state.transformSystem.Update(*state.world);
    state.boundsSystem.Update(*state.world);

    // Keine Kamera in der Welt — Standard-Kamera automatisch anlegen damit
    // der Render-Pass nicht fehlschlaegt (z.B. bei reinen Fenster-Beispielen).
    {
        bool hasMainCamera = false;
        state.world->View<engine::CameraComponent>([&](LPENTITY, engine::CameraComponent& c)
        {
            if (c.isMainCamera) hasMainCamera = true;
        });
        if (!hasMainCamera)
            CreateCamera("__DefaultCamera");
    }

    // Rigs can arrive from scene files or script prefab spawns, not only from
    // CreateEntityFromAsset: keep both systems available from the first frame
    // (they cost nothing without SkinComponent/AnimationPlayerComponent).
    EnsureAnimationSystems(state);

    auto step = []() -> int
    {
        State& state = Get();
        if (state.renderLoop.ShouldExit()) return 1;
        engine::platform::IWindow* window = state.renderLoop.GetWindow();
        engine::platform::IInput* input = state.renderLoop.GetInput();
        if (!state.platform || !window || !input)
        {
            engine::Debug::LogError("krom.h: runtime frame failed - platform/window/input missing");
            return -4;
        }

        state.timing.BeginFrame();
#ifdef KROM_APP_USE_WEB_PLATFORM
        internal::PollWebScenes(MakeSceneContext(state));
        const int measureScene = EM_ASM_INT({
            return globalThis.kromMeasure ? globalThis.kromMeasure.next() : 0;
        });
        if (measureScene > 0) (void)LoadScene(measureScene);
#endif
        state.platform->PumpEvents();
        const engine::platform::WindowEventState windowState = window->PumpEvents(*input);

        if (windowState.resized)
        {
            const uint32_t resizeWidth = windowState.framebufferWidth > 0u ? windowState.framebufferWidth : windowState.width;
            const uint32_t resizeHeight = windowState.framebufferHeight > 0u ? windowState.framebufferHeight : windowState.height;
            state.renderLoop.GetRenderSystem().HandleResize(resizeWidth, resizeHeight);
        }

        if (windowState.quitRequested || window->ShouldClose())
        {
            state.timing.EndFrame();
            return 1;
        }

        // Spielzeit: alles Gameplay (Tick, Systeme, Scripts, Physik, Animation)
        // laeuft mit dem skalierten Delta; TimeScale aus dem letzten Frame.
        // BeginFrame leert auch den Bildschirmtext des letzten Frames.
        engine::gameplay::GameSimulation& game = state.game;
        game.SetAudioDevice(state.config.audioDevice);
        const float unscaledDeltaSeconds =
#ifdef KROM_APP_USE_WEB_PLATFORM
            std::min(state.timing.GetDeltaSecondsF(), 0.1f);
#else
            state.timing.GetDeltaSecondsF();
#endif

        // Bildschirmtext auf den aktuellen Backbuffer einstellen.
        {
            engine::addons::text::TextRenderer& text = game.Text();
            if (!state.textConfigured)
            {
                const auto fonts = engine::addons::text::DefaultFontCandidates(state.assetRoot, state.engineAssetRoot);
                text.SetFontCandidates(fonts);
                game.Ui().SetDefaultFonts(fonts);
                state.textConfigured = true;
            }
            engine::renderer::RenderSystem& renderSystem = state.renderLoop.GetRenderSystem();
            const engine::renderer::ISwapchain* textSwapchain = renderSystem.GetSwapchain();
            text.SetViewport(
                (textSwapchain && textSwapchain->GetWidth() > 0u) ? textSwapchain->GetWidth() : state.config.width,
                (textSwapchain && textSwapchain->GetHeight() > 0u) ? textSwapchain->GetHeight() : state.config.height);
            if (textSwapchain)
                text.SetTargetFormat(textSwapchain->GetBackbufferFormat());
        }

        const engine::script::PrefabInstantiateFn instantiatePrefab =
            [&state](std::string_view prefabAssetPath,
                     const engine::math::Vec3& position,
                     const engine::math::Quat& rotation,
                     const engine::math::Vec3& scale) -> LPENTITY
            {
                return internal::InstantiatePrefabForScript(MakePrefabSpawnContext(state), prefabAssetPath, position, rotation, scale);
            };
        const std::function<void(LPENTITY, LPENTITY)> prefabInstantiated =
            [&state](LPENTITY owner, LPENTITY root) { internal::RegisterScriptSpawn(MakeSceneContext(state), owner, root); };
        engine::gameplay::GameSimulationHooks hooks{};
        hooks.instantiatePrefab  = &instantiatePrefab;
        hooks.prefabInstantiated = &prefabInstantiated;
        hooks.materials = &state.materialSystem;
        hooks.jobs = &state.jobSystem;
#ifdef KROM_WITH_2D
        hooks.sprites2d = internal::ScriptService2D(internal::Get2DContext());
        hooks.physicsShapes = internal::PhysicsShapes2D();
#endif
        WrapperRenderSettingsService renderSettings(state);
        hooks.renderSettings = &renderSettings;
        hooks.destroyEntity = [&state](LPENTITY id)
        {
            internal::ForgetDestroyedEntities(state.sceneManager, *state.world, id);
            internal::DestroyEntityRecursive(*state.world, id);
        };
        hooks.quit = [] { Quit(); };
        hooks.loadScene = [](const engine::script::SceneLoadRequest& request)
        {
            if (!request.path.empty())
            {
                if (request.additive) (void)LoadSceneAdditive(request.path.c_str());
                else                  (void)LoadScene(request.path.c_str());
            }
            else if (request.index > 0)
            {
                if (request.additive) (void)LoadSceneAdditive(request.index);
                else                  (void)LoadScene(request.index);
            }
        };

        // Frame order lives in GameSimulation::RunFrame (shared with editor play).
        engine::gameplay::GameFrameSteps steps{};
        steps.transforms = &state.transformSystem;
        steps.bounds     = &state.boundsSystem;
        steps.animation  = state.animationSystem.get();
        steps.beforeScripts = [&state](float deltaSeconds)
        {
#ifdef KROM_WITH_2D
            // Sprite clips before user code and scripts: both see this frame's events.
            internal::Update2DAnimations(*state.world, deltaSeconds);
            internal::Update2DCollisions(*state.world);
#endif
            if (state.tickCallback)
                state.tickCallback(deltaSeconds);
            for (auto& sys : state.userSystems)
                sys(*state.world, deltaSeconds);
        };
        steps.beforeTransforms = [&state]()
        {
            engine::mesh_renderer::UpdateLocalBoundsFromMeshes(*state.world, state.assetRegistry);
        };
        // Frame time follows the display (vsync on the window's monitor).
        if (const engine::platform::IWindow* window = state.renderLoop.GetWindow())
            game.SetDisplay(window->GetRefreshRateHz(), state.renderLoop.GetRenderSystem().IsPresentVsync());
        game.RunFrame(*state.world, unscaledDeltaSeconds, input, hooks, steps);

        // GPU upload of the bone palettes written by the AnimationSystem.
        if (state.skinningSystem)
            state.skinningSystem->Upload(*state.world);

        if (state.editorLiveStateEnabled)
        {
            state.runtimeStateWriteTimer += unscaledDeltaSeconds;
            if (state.runtimeStateWriteTimer >= 0.1f)
            {
                state.runtimeStateWriteTimer = 0.0f;
                internal::WriteRuntimeStateSnapshot(MakeProjectStateContext(state));
            }
        }

        const engine::renderer::ISwapchain* swapchain = state.renderLoop.GetRenderSystem().GetSwapchain();
        const uint32_t viewportWidth = (swapchain && swapchain->GetWidth() > 0u)
            ? swapchain->GetWidth()
            : state.config.width;
        const uint32_t viewportHeight = (swapchain && swapchain->GetHeight() > 0u)
            ? swapchain->GetHeight()
            : state.config.height;
        state.lastViewportWidth = viewportWidth;
        state.lastViewportHeight = viewportHeight;
#ifdef KROM_WITH_2D
        // Ortho size and aspect of the 2D cameras for this window size.
        internal::Update2DCameras(*state.world, viewportWidth, viewportHeight);
#endif

        engine::renderer::RenderView view{};
        if (!engine::addons::camera::BuildPrimaryRenderView(
                *state.world,
                viewportWidth,
                viewportHeight,
                view,
                state.cameraOptions))
        {
            engine::Debug::LogError("krom.h: failed to build primary render view - create a main camera first");
            state.timing.EndFrame();
            return -3;
        }

        engine::renderer::FramePipelineCallbacks frameCallbacks;
#ifdef KROM_APP_USE_WEB_PLATFORM
        auto *surface = state.renderLoop.GetRenderSystem().GetSwapchain();
        if (EM_ASM_INT({return Module.galleryHold === true ? 1 : 0;}) || !surface->AcquireForFrame())
        {
            state.timing.EndFrame();
            return surface->NeedsRecreate() ? -4 : 0;
        }
#else
        // The prepass only runs when an add-on (GTAO) asks for an opaque input.
        view.enableDepthPrepass = true;
        if (!state.projectSettings.rendering.automaticMeshLod)
            view.meshLodErrorPixels = 0.f;

        // Post-process volumes at the camera over the scene and project values.
        internal::ApplyPostProcessVolumes(state.render, *state.world, view.cameraPosition);

        // Text-Overlay im UI-Pass; Atlas/Pipeline vorher ausserhalb des Passes anlegen.
        if (engine::renderer::IDevice* device = state.renderLoop.GetRenderSystem().GetDevice())
            game.Text().Prepare(*device);
        engine::addons::text::AddTextCallback(frameCallbacks, game.Text());

#ifdef KROM_WRAPPER_HAS_UI
        // UI layouts of the scene, below the text of the scripts.
        if (engine::renderer::IDevice* device = state.renderLoop.GetRenderSystem().GetDevice(); device && swapchain)
        {
            const engine::addons::ui::UiFrame& uiFrame = game.Ui().Update(*state.world, viewportWidth, viewportHeight);
            (void)state.uiRenderer.Prepare(*device, uiFrame, game.Ui(), swapchain->GetBackbufferFormat());
            if (uiFrame.present)
                frameCallbacks.Register("frame.game_ui", [&state](const engine::renderer::RGExecContext& execCtx) {
                    state.uiRenderer.Draw(execCtx);
                });
        }
#endif

#ifdef KROM_WRAPPER_HAS_PARTICLES
        // Particle pass only when there is something to draw.
        if (!state.particleLoaderConfigured)
        {
            state.particleView.UseAssetTextures(state.assetPipeline, state.assetRegistry);
            state.particleLoaderConfigured = true;
        }
        if (engine::renderer::IDevice* particleDevice = state.renderLoop.GetRenderSystem().GetDevice())
            state.particleView.Submit(game.Particles(), view, particleDevice, frameCallbacks);
#endif
#ifdef KROM_WITH_2D
        // Sprites in the late scene pass, in front of the particle effects' callback.
        if (engine::renderer::IDevice* spriteDevice = state.renderLoop.GetRenderSystem().GetDevice())
            internal::Submit2D(internal::Get2DContext(), view, spriteDevice, frameCallbacks);
#endif

        // Diagnostics without the editor: KROM_GPU_PASS_TIMING_LOG=1 measures the GPU
        // time per pass and logs the smoothed values about every two seconds.
        {
            static const bool logGpuPasses = [] {
                const char* v = std::getenv("KROM_GPU_PASS_TIMING_LOG");
                return v && v[0] == '1';
            }();
            if (logGpuPasses)
            {
                engine::renderer::RenderSystem& rs = state.renderLoop.GetRenderSystem();
                rs.SetGpuPassTimingEnabled(true);
                static double nextLogSeconds = 0.0;
                const double now = state.timing.GetRawTimestampSeconds();
                if (nextLogSeconds == 0.0)
                    nextLogSeconds = now + 2.0;
                if (now >= nextLogSeconds)
                {
                    nextLogSeconds = now + 2.0;
                    const engine::renderer::GpuPassTimingReport report = rs.GetGpuPassTimings();
                    std::string line;
                    for (const engine::renderer::GpuPassTiming& pass : report.passes)
                    {
                        char entry[160];
                        std::snprintf(entry, sizeof(entry), " %s=%.3f", pass.name.c_str(), pass.ms);
                        line += entry;
                    }
                    engine::Debug::LogWarning("KromWrapper.cpp: GPU pass ms (%s, %ux%u): total=%.3f%s",
                        rs.GetDevice() ? rs.GetDevice()->GetBackendName() : "?",
                        rs.GetSwapchain() ? rs.GetSwapchain()->GetWidth() : 0u,
                        rs.GetSwapchain() ? rs.GetSwapchain()->GetHeight() : 0u,
                        report.totalMs, report.supported ? line.c_str() : " (no GPU timestamps)");
                }
            }
        }

#endif
        if (!state.renderLoop.GetRenderSystem().RenderFrame(*state.world, state.materialSystem, view, state.timing, frameCallbacks))
        {
            state.timing.EndFrame();
            if (state.renderLoop.ShouldExit())
                return 1;
            return -4;
        }

        state.timing.EndFrame();

#ifdef KROM_APP_USE_WEB_PLATFORM
        EM_ASM({
            if (globalThis.kromMeasure) globalThis.kromMeasure.frame();
            if (Module.galleryStep) {
                Module.galleryHold = true;
                Module.galleryStep(Module.galleryFrame,$0);
            }
        }, view.cameraPosition.x);
#else
        // Between frames, like the editor (UpdateSurfaceCache).
        internal::TickGlobalIllumination(state.render, state.renderLoop.GetRenderSystem().GetGpuPassTimings());

#ifdef _WIN32
        if (engine::platform::metrics::enabled)
        {
            uint64_t bytes = 0;
            state.assetRegistry.textures.ForEach([&](auto, const auto& texture) {
                if (texture.gpuStatus.uploaded) bytes += texture.uploadedBytes;
            });
            auto& peak = engine::platform::metrics::peakTextureBytes;
            peak = std::max(peak,bytes);
        }
#endif
        static uint32_t s_debugFrameCounter = 0u;
        if (s_debugFrameCounter < 5u)
        {
            const auto& stats = state.renderLoop.GetRenderSystem().GetStats();
            engine::Debug::Log(
                "krom.h: frame=%u proxies=%u visible=%u opaque=%u transparent=%u shadow=%u instancedGroups=%u instancedObjects=%u savedDraws=%u uploadedBytes=%llu",
                s_debugFrameCounter,
                stats.totalProxyCount,
                stats.visibleProxyCount,
                stats.opaqueDraws,
                stats.transparentDraws,
                stats.shadowDraws,
                stats.instancedDraws,
                stats.instancedObjects,
                stats.instancingSavedDraws,
                static_cast<unsigned long long>(stats.uploadedBytes));
            ++s_debugFrameCounter;
        }
#endif
        return 0;
    };
#ifdef KROM_APP_USE_WEB_PLATFORM
    static auto frame = step;
    emscripten_set_main_loop([] {
        const int result = frame();
        if (!result) return;
        emscripten_cancel_main_loop();
        if (result < 0) engine::Debug::LogError("Web frame failed: %d", result);
        Shutdown();
    }, 0, 0);
    return 0;
#else
    int result = 0;
    while ((result = step()) == 0) {}
    if (result < 0) return result;
    state.running = false;
    return 0;
#endif
}

int Run(TickFn fn)
{
    OnUpdate(std::move(fn));
    return Run();
}

void Shutdown()
{
    State& state = Get();
    // Let jobs started by game code finish while everything they may use still exists.
    state.jobSystem.WaitIdle();
    state.running = false;
    state.initialized = false;
    state.featuresRegistered = false;
    state.tickCallback = {};
    state.initCallback = {};
    internal::ClearScenes(state.sceneManager);
    state.prefabCache.clear();
    state.texturePaths.clear();
    state.runtimeMaterialCache.clear();
    state.surfaces.clear();
    state.nextSurfaceId = 1u;
    state.sceneManager.nextSceneId = 1u;
    state.projectRoot.clear();
    state.sceneManager.projectScenePaths.clear();
    if (state.activeEnvironment.IsValid())
    {
        state.renderLoop.GetRenderSystem().DestroyEnvironment(state.activeEnvironment);
        state.activeEnvironment = engine::renderer::EnvironmentHandle::Invalid();
    }
    engine::addons::prefab::SetPrefabAssetPipeline(nullptr);
    state.assetPipeline.reset();
    state.skinningSystem.reset();
    state.animationSystem.reset();
    state.game.Shutdown();
    if (engine::renderer::IDevice* device = state.renderLoop.GetRenderSystem().GetDevice())
    {
        device->WaitIdle();
        state.game.Text().OnDeviceShutdown();
#ifdef KROM_WRAPPER_HAS_PARTICLES
        state.particleView.OnDeviceShutdown();
#endif
#ifdef KROM_WRAPPER_HAS_UI
        state.uiRenderer.OnDeviceShutdown();
#endif
#ifdef KROM_WITH_2D
        internal::Shutdown2DDevice();
#endif
    }
#ifdef KROM_WITH_2D
    internal::Reset2D();
#endif
    state.lastViewportWidth = 0u;
    state.lastViewportHeight = 0u;
    state.textConfigured = false;
    state.world.reset();
    state.renderLoop.Shutdown();
    // Last: the pool stops after everything that used it.
    state.jobSystem.Shutdown();
    engine::platform::MountAssetPackages({}, {});
    state.platform.reset();
}

// =============================================================================
// Scene-Management (KromSceneManager.cpp)
// =============================================================================

LPSCENE LoadScene(const char* path)
{
    State& state = Get();
    if (!EnsureInitialized() || !path)
        return NULL_SCENE;
    return internal::LoadScene(MakeSceneContext(state), path);
}

LPSCENE LoadScene(int sceneIndex)
{
    return internal::LoadScene(Get().sceneManager, sceneIndex);
}

int GetSceneCount()
{
    return internal::GetSceneCount(Get().sceneManager);
}

LPSCENE LoadSceneAdditive(const char* path)
{
    State& state = Get();
    if (!EnsureInitialized() || !path)
        return NULL_SCENE;
    return internal::LoadSceneAdditive(MakeSceneContext(state), path);
}

LPSCENE LoadSceneAdditive(int sceneIndex)
{
    return internal::LoadSceneAdditive(Get().sceneManager, sceneIndex);
}

LPSCENE LoadSceneAsync(const char* path)
{
    State& state = Get();
    if (!EnsureInitialized() || !path)
        return NULL_SCENE;
    return internal::LoadSceneAsync(MakeSceneContext(state), path);
}

bool IsSceneReady(LPSCENE scene)
{
    return internal::IsSceneReady(Get().sceneManager, scene);
}

bool ActivateScene(LPSCENE scene)
{
    return internal::ActivateScene(MakeSceneContext(Get()), scene);
}

void UnloadScene(LPSCENE scene)
{
    internal::UnloadScene(MakeSceneContext(Get()), scene);
}

void UnloadAll()
{
    internal::UnloadAll(MakeSceneContext(Get()));
}

void SetPersistent(LPENTITY entity)
{
    internal::SetPersistent(Get().sceneManager, entity);
}

void SetScenePersistent(LPSCENE scene)
{
    internal::SetScenePersistent(MakeSceneContext(Get()), scene);
}

LPENTITY FindEntity(const char* name)
{
    return internal::FindEntity(Get().world.get(), name);
}

LPENTITY GetMainCamera()
{
    return internal::GetMainCamera(Get().world.get());
}

LPENTITY FindEntityInScene(LPSCENE scene, const char* name)
{
    return internal::FindEntityInScene(MakeSceneContext(Get()), scene, name);
}

} // namespace Krom
