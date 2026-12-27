#pragma once

#include "core/Math.hpp"
#include "renderer/BackgroundMode.hpp"
#include "renderer/RenderFrameConstants.hpp"
#include "renderer/RenderLayers.hpp"
#include "renderer/RendererTypes.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace engine::renderer {

struct FrameGraphRuntimeBindings;

// Temporary view-local material, applied only to the extracted draw list.
struct ViewMaterialOverride
{
    EntityID entity = NULL_ENTITY;
    uint32_t submesh = UINT32_MAX;
    MaterialHandle material = MaterialHandle::Invalid();
};

struct RenderView
{
    math::Mat4 view = math::Mat4::Identity();
    math::Mat4 projection = math::Mat4::Identity();
    math::Vec3 cameraPosition{0.f, 0.f, 0.f};
    math::Vec3 cameraForward{0.f, 0.f, 1.f};
    math::Vec3 ambientColor{0.03f, 0.03f, 0.03f};
    float ambientIntensity = 1.f;
    float nearPlane = 0.1f;
    float farPlane = 1000.f;
    uint32_t debugFlags = 0u;          // DebugFlags bitfield.
    /// Welche Render-Layer diese Kamera sieht.
    /// LAYER_ALL (0xFFFFFFFF) = alles sichtbar (Editor-Kamera Default).
    /// LAYER_DEFAULT (0x1)    = nur Szenenobjekte, keine Editor-Gizmos.
    uint32_t visibilityLayerMask = LAYER_ALL;
    /// Welche Lights diese Kamera/Preview fuer dynamische Beleuchtung sieht.
    /// Separat vom Mesh-Culling, damit isolierte Editor-Previews keine Szenenlichter erben.
    /// Default excludes the editor preview bits so preview light rigs never reach scene views.
    uint32_t lightLayerMask = LAYER_ALL & ~LAYER_EDITOR_PREVIEW_MASK;
    /// Lights sharing any bit with this mask are rejected, even if they match lightLayerMask.
    /// Isolated previews set it to ~lightLayerMask so scene lights (default mask LAYER_ALL)
    /// are dropped and only lights carrying exclusively the preview bit remain.
    uint32_t lightLayerExcludeMask = LAYER_NONE;
    BackgroundMode backgroundMode = BackgroundMode::ClearColor;
    bool enableBloom = true;
    bool enableShadows = true;
    bool enableAmbientOcclusion = true;
    // Main scene/game views opt in; previews, captures and probe bakes keep the
    // single-pass path. The prepass only runs when an add-on asks for an input
    // of the opaque pass (FrameRecipe::opaqueInputs, e.g. GTAO).
    bool enableDepthPrepass = false;
    std::array<float, 4> clearColor{0.3f, 0.3f, 0.3f, 1.f};
    /// Optional (Editor-Viewport): Szene in dieses Ziel in eigener Groesse rendern,
    /// der Backbuffer erhaelt dann nur noch die UI (die das Ziel als Textur zeigt).
    /// Wirkt nur fuer den Hauptframe mit UI; ungueltig = Szene direkt in den Backbuffer.
    RenderTargetHandle sceneOutputRT;
    TextureHandle sceneOutputTex;
    uint32_t sceneOutputWidth = 0u;
    uint32_t sceneOutputHeight = 0u;
    ViewMaterialOverride materialOverride{};
    bool enableSelectionOutline = true;
    // Screen-space reflections (SSR add-on); off for captures and previews.
    bool enableScreenSpaceReflections = true;
    // false: neutral exposure (1) instead of the one of the scene, for isolated previews.
    bool useSceneExposure = true;
    float meshLodErrorPixels = 0.75f; // 0 keeps the original geometry
};

struct RenderPassTiming
{
    std::array<char, 96> name{};
    float cpuMs = 0.0f;
};

// CPU time of one scene extraction step (ISceneExtractionStep::GetName()).
struct ExtractStepTiming
{
    std::array<char, 48> name{};
    float cpuMs = 0.0f;
};
inline constexpr size_t kMaxExtractStepTimings = 12u;

struct OpaqueCpuTimings
{
    float setupMs = 0.f;
    float materialMs = 0.f;
    float drawMs = 0.f;
    uint32_t materialBinds = 0u;
    uint32_t draws = 0u;
};

// Opaque and transparent items of a view: submitted, or left out because their
// material (shader still compiling or failed) or their mesh is not on the GPU.
struct SceneDrawCounts
{
    uint32_t drawn = 0u;
    uint32_t skipped = 0u;
};

// Shadow pass: draw items actually submitted over all shadow views and the
// items skipped by per-view caster culling (a merged instanced draw counts once).
struct ShadowDrawStats
{
    uint32_t views = 0u;
    uint32_t drawn = 0u;
    uint32_t culled = 0u;
    uint32_t cachedViews = 0u;   // views whose cached atlas tile was kept
    uint32_t staticDrawn = 0u;    // static casters drawn into the static atlas
    uint32_t staticRebuilds = 0u; // static tiles drawn completely
    uint32_t staticScrolls = 0u;  // static tiles of moved cascades (border strips only)
};

struct RenderStats
{
    uint64_t frameIndex = 0u;
    uint32_t totalProxyCount = 0u;
    uint32_t visibleProxyCount = 0u;
    uint32_t opaqueDraws = 0u;
    uint32_t transparentDraws = 0u;
    uint32_t shadowDraws = 0u;
    uint32_t instancedDraws = 0u;
    uint32_t instancedObjects = 0u;
    uint32_t instancingSavedDraws = 0u;
    uint64_t lodFullTriangles = 0u;    // opaque, before GPU visibility tests
    uint64_t lodTriangles = 0u;
    uint32_t lodReduced = 0u;
    uint32_t lodInstanced = 0u;
    uint32_t graphPassCount = 0u;
    uint32_t graphTransitionCount = 0u;
    uint32_t pooledTransientTargets = 0u;
    uint32_t peakActiveWorkers = 0u;
    uint64_t uploadedBytes = 0u;
    float collectUploadsMs = 0.0f;  // includes buildQueuesMs
    float buildQueuesMs = 0.0f;     // culling, draw lists, per-object constants
    float commitUploadsMs = 0.0f;
    float buildGraphMs = 0.0f;
    float prepareFrameMs = 0.0f;
    float collectShadersMs = 0.0f;
    float collectMaterialsMs = 0.0f;
    float parallelSectionMs = 0.0f;
    float executeMs = 0.0f;
    float executeRecordMs = 0.0f;
    float extractMs = 0.0f;   // all scene extraction steps of the view
    float extractAllViewsMs = 0.0f; // the same summed over every view of the frame (offscreen included)
    uint32_t extractViews = 0u;
    std::array<ExtractStepTiming, kMaxExtractStepTimings> extractSteps{};
    std::array<RenderPassTiming, 3> slowestPasses{};
    OpaqueCpuTimings opaqueCpu{};
    ShadowDrawStats shadowPass{};
    SceneDrawCounts sceneDraws{};
    float executeSubmitMs = 0.0f;
    float executePresentMs = 0.0f;
    float backendBeginFrameMs = 0.0f;
    float backendAcquireMs = 0.0f;
    float backendQueueSubmitMs = 0.0f;
    float backendPresentMs = 0.0f;
    float backendGpuFrameMs = 0.0f;
    float backendCpuStallMs = 0.0f;   // see BackendFrameDiagnostics::cpuStallMs
    uint32_t backendCpuStalls = 0u;
    uint32_t backendDescriptorRematerializations = 0u;
    uint32_t backendDescriptorSetAllocations = 0u;
    uint32_t backendDescriptorSetUpdates = 0u;
    uint32_t backendDescriptorSetBinds = 0u;
};

struct FrameStageStatus
{
    bool succeeded = false;
    std::string errorMessage;

    void MarkSucceeded()
    {
        succeeded = true;
        errorMessage.clear();
    }

    void MarkFailed(std::string message)
    {
        succeeded = false;
        errorMessage = std::move(message);
    }
};

struct FrameConstantsResult
{
    math::Mat4 projectionForBackend = math::Mat4::Identity();
    math::Mat4 viewProjForBackend = math::Mat4::Identity();
    FrameConstants frameConstants{};
    // The same with the camera matrices as the stage set them, before a
    // contributor changed them (temporal AA shifts the projection inside the
    // pixel): for what is drawn over the finished image (editor gizmos).
    FrameConstants overlayFrameConstants{};
};

struct FrameShaderResult
{
    std::vector<ShaderHandle> shaderRequests;
    std::vector<MaterialHandle> materialRequests;
};

} // namespace engine::renderer
