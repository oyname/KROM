#pragma once

#include "app/AppScene.hpp"
#include "addons/camera/CameraComponents.hpp"
#include "addons/camera/CameraViewBuilder.hpp"
#include "addons/debug_draw/DebugDraw.hpp"
#include "addons/particles/ParticleView.hpp"
#include "addons/particles/ParticleSystem.hpp"
#include "addons/ui/UiRenderer.hpp"
#include "addons/probes/ProbeBake.hpp"
#include "addons/ssr/SsrPass.hpp"
#include "addons/hiz/HiZ.hpp"
#include "addons/forward/GpuDrawSettings.hpp"
#include "addons/contact_shadow/ContactShadowPass.hpp"
#include "addons/surface_cache/SurfaceCacheTypes.hpp"
#include "addons/radiance_cascades/RadianceCascadesFeature.hpp"
#include "addons/shadow/ShadowExtraction.hpp"
#include "addons/lighting/LightingComponents.hpp"
#include "addons/mesh_renderer/MeshBounds.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "scene/BoundsSystem.hpp"
#include "events/EventBus.hpp"
#include "jobs/JobSystem.hpp"
#include "platform/StdTiming.hpp"
#include "renderer/IDevice.hpp"
#include "platform/IWindow.hpp"
#include "core/ProjectSettings.hpp"
#include "app/editor/AssistantProcess.hpp"
#include "app/editor/BuildProcess.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <unordered_map>
#include <vector>

#ifdef KROM_EDITOR_HAS_IMGUI
#include "addons/editor/EditorFeature.hpp"
#include "addons/editor/EditorAssetBrowser.hpp"
#include "addons/animation/AnimationSystem.hpp"
#include "addons/animation/SkinningSystem.hpp"
#include "addons/mcp/McpServer.hpp"
#include "addons/gameplay/GameSimulation.hpp"
#endif
#include "addons/script/IRenderSettingsService.hpp"
#include "addons/script/ScriptRegistry.hpp"
#include "app/editor/ScriptModuleHost.hpp"

namespace engine::serialization { struct JsonValue; }
namespace engine::script { class ISprite2DService; }

namespace engine::app {

struct McpTimelineHub;   // KromEditorAppMcp.cpp: device frame timeline shared by gpu_timeline calls

struct EditorUiPreview;   // KromEditorAppMcpUi.cpp

struct KromEditorAppConfig
{
    // -- Window --
    std::string                    windowTitle = "KROM Editor";
    uint32_t                       width       = 1280u;
    uint32_t                       height      = 720u;
    platform::WindowMode           windowMode  = platform::WindowMode::Windowed;
    bool                           visible = true;

    // -- Rendering --
    renderer::DeviceFactory::BackendType backend = renderer::DeviceFactory::BackendType::Vulkan;
    bool                 enableDebugLayer = true;
    std::array<float, 4> clearColor       = { 0.3f, 0.3f, 0.3f, 1.f };
    bool                 enableForwardPlus = false;
    bool                 enableGtao        = false;
    bool                 enableContactShadows = false;
    // Surface cache GI test (doc/PLAN_GI.md, package 2); registered but off until switched on.
    bool                 enableSurfaceCache = false;
    uint32_t             maxShadowLights   = 16u;
    uint32_t             maxShadowViews    = 64u;

    // -- World --
    math::Vec3 ambientColor     { 0.06f, 0.06f, 0.08f };
    float      ambientIntensity = 1.0f;
};

// Laufender Runtime-Build (Play/Export) im Hintergrund-Thread; Definition in KromEditorApp.cpp.
struct RuntimeBuildJob;

// Everything an export needs, fixed when the export starts: edits made in the
// editor while it runs (backend, scenes, assets, settings) do not leak into it.
struct ProjectExportPlan
{
    engine::app::build::ProcessCommand packCommand{};
    std::filesystem::path buildDir;    // runtime build tree (runtime-<profile>)
    std::filesystem::path exportDir;   // Build/<profile>-<backend>
    std::filesystem::path stagingDir;  // Build/.staging-<profile>-<backend>: Content/ + krom-project.json
    std::string runtimeTarget;
    engine::renderer::DeviceFactory::BackendType backend = engine::renderer::DeviceFactory::BackendType::Vulkan;
};
struct SceneLoadJob;

class KromEditorApp
{
public:
    KromEditorApp() = default;
    ~KromEditorApp();

    KromEditorApp(const KromEditorApp&) = delete;
    KromEditorApp& operator=(const KromEditorApp&) = delete;

    [[nodiscard]] bool Initialize(const KromEditorAppConfig& config);
    [[nodiscard]] int Run(IAppScene& scene);
    void Shutdown();

private:
    friend struct EditorLoadingSmokeTest;
    bool m_maximizeAfterProjectLoad = false;
    [[nodiscard]] bool InitializePlatform();
    [[nodiscard]] bool InitializeRenderLoop();
    [[nodiscard]] bool InitializeAssetPipeline();
    [[nodiscard]] bool InitializeTonemapMaterial();
    [[nodiscard]] std::filesystem::path GetCurrentAssetRoot() const;
    [[nodiscard]] std::filesystem::path GetCurrentShaderCacheDir() const;
#ifdef KROM_EDITOR_HAS_IMGUI
    [[nodiscard]] std::filesystem::path GetCurrentEditorScenePath() const;
    // Pfad für einen beliebigen Szenennamen (ohne .json-Suffix).
    [[nodiscard]] std::filesystem::path GetEditorScenePath(const std::string& sceneName) const;
    [[nodiscard]] std::filesystem::path GetCurrentProjectFilePath() const;
    [[nodiscard]] bool SaveProjectFile(bool saveScene = true);
    [[nodiscard]] bool LoadProjectFile(const std::string& projectPath, bool stageInitialScene = false);
    bool FinishProjectLoad(bool sceneLoaded);
    void WarnIfProjectPathTooLong();
    [[nodiscard]] bool CreateEditorProject(const std::string& projectName,
                                           const std::string& parentDirectory,
                                           renderer::DeviceFactory::BackendType backend);
    void ApplyEditorProjectPaths(bool preloadTextures = true);
    void ProcessEditorFileDrops();
    [[nodiscard]] bool SaveEditorScene();
    void DeleteUnusedProbeFiles();
    [[nodiscard]] bool WriteEditorScene(const std::filesystem::path& path);
    // Entities of the primary scene as saved (without editor metadata).
    [[nodiscard]] std::string SerializeEditorSceneEntities();
    // Scene content to compare against the last load/save: entities and environment,
    // not the editor camera. Empty when unknown.
    [[nodiscard]] std::string EditorSceneContentSignature();
    void RememberSavedSceneContent();
    [[nodiscard]] bool IsEditorSceneModified();
    // Leaving the scene: saves it unless the user chose "don't save" (consumed here).
    [[nodiscard]] bool SaveSceneBeforeLeaving();
    std::string m_savedSceneContent;
    // clearFirst=true (Default): löscht alle Entities vor dem Laden (normaler Reload).
    // clearFirst=false: behält bestehende Entities (genutzt von SwitchEditorScene).
    // sceneTag: wenn nicht leer, wird dieser Name zum Tagging neuer Entities verwendet
    //           (anstelle von m_currentSceneName) — für additives Laden fremder Szenen.
    [[nodiscard]] bool LoadEditorScene(bool clearFirst = true,
                                       const std::string& sceneTag = "",
                                       const serialization::JsonValue* preparedRoot = nullptr,
                                       bool deferSync = false);
    enum class SceneSyncStep { All, Hierarchy, Meshes, Materials, Prefabs, Finalize };
    void SyncEditorSceneState(SceneSyncStep step = SceneSyncStep::All);
    // Surface cache GI test: editor settings to the add-on, measuring and check (once per frame).
    void UpdateSurfaceCache();
    void UpdateHiZ();
    // Erstellt fehlende Kamera-Gizmo-Entities (camera.glb) für alle CameraComponent-Entities.
    // Wird am Ende von SyncEditorSceneState() aufgerufen — nach jedem Scene-Load.
    void EnsureCameraGizmos();
    // Synchronisiert Position/Rotation aller Gizmo-Entities mit ihrer verknüpften Kamera.
    // Wird jeden Frame in Run() aufgerufen, bevor m_transformSystem.Update() läuft.
    void SyncCameraGizmoTransforms();
    void EnsureMaterialPreviewEntity();
    void SyncMaterialPreviewEntity();
    // Camera-relative lighting for the material preview, prefab preview and asset
    // thumbnails. Each rig lives on its own light layer bit and is only visible to its view.
    // Must run after ProcessAssetThumbnailQueue so a newly queued thumbnail is lit at once.
    void SyncPreviewLightRigs();
    [[nodiscard]] bool BuildMaterialPreviewRenderView(renderer::RenderView& outView) const noexcept;
    [[nodiscard]] bool BuildAnimationPreviewRenderView(renderer::RenderView& outView) const noexcept;
    [[nodiscard]] bool BuildParticlePreviewRenderView(renderer::RenderView& outView) const noexcept;
    // Prefab-Modus verlassen (speichert das Prefab, stellt die Szene her), bevor
    // eine Szenen-Aktion laeuft; false, wenn das Prefab nicht gespeichert werden konnte.
    bool LeavePrefabMode();
    [[nodiscard]] bool BuildPrefabPreviewRenderView(renderer::RenderView& outView) const noexcept;
    void ProcessAssetThumbnailQueue();
    // After the frame: ready, failed or render again (see EvaluateThumbnailRender).
    void FinishAssetThumbnailRender(const renderer::OffscreenRenderResult& result);
    // Takes the active thumbnail off the renderer. One still waiting for its image
    // gets this status, so it never stays in Rendering.
    void ReleaseActiveAssetThumbnail(renderer::addons::editor::AssetBrowserState::PreviewStatus status);
    // Bild eines Panels (Viewport, Game-Reiter): eigenes Ziel in Panelgroesse.
    struct PanelTarget
    {
        RenderTargetHandle rt;
        uint32_t width = 0u;
        uint32_t height = 0u;
        void* textureId = nullptr;
        uint32_t pendingWidth = 0u;
        uint32_t pendingHeight = 0u;
        uint32_t stableFrames = 0u;
    };
    // Ziel an die vom Panel gewuenschte Groesse anpassen (0 = Panel verdeckt: behalten).
    void UpdatePanelTarget(PanelTarget& target, uint32_t width, uint32_t height, const char* debugName);
    void ReleasePanelTarget(PanelTarget& target);
    // Ohne ImGui (Shutdown): nur das Ziel freigeben.
    void DestroyPanelTargetNoImGui(PanelTarget& target);
    [[nodiscard]] bool BuildAssetThumbnailRenderView(renderer::RenderView& outView) const noexcept;
    // Wechselt zu einer anderen Szene (speichert aktuelle, entfernt nicht-persistente
    // Entities wenn !additive, lädt neue Szene).
    // additive=true: primäre Szene bleibt, neue Szene wird additiv geladen.
    bool SwitchEditorScene(const std::string& sceneName, bool additive, bool prepareOnly = false);
    void ProcessPendingSceneSwitch();
    void ShowSceneLoadProgress(float progress, const char* phase);
    std::string m_pendingSceneSwitch;
    bool m_pendingSceneAdditive = false;
    std::shared_ptr<SceneLoadJob> m_sceneLoadJob;
    // Entlädt alle Entities einer additiv geladenen Szene (via EditorSceneTagComponent).
    bool UnloadEditorScene(const std::string& sceneName);
    // Erstellt eine neue leere Szene und wechselt zu ihr.
    bool NewEditorScene(const std::string& sceneName);
    bool NewEditorSceneInDir(const std::string& sceneName, const std::string& targetDir);
    // Benennt eine Szene und ihre gespeicherten Referenzen und Exporte um.
    [[nodiscard]] bool RenameEditorScene(const std::string& oldName, const std::string& newName);
    // Löscht eine Szene: Datei + alle internen Referenzen.
    [[nodiscard]] bool DeleteEditorScene(const std::string& sceneName);
    // Exportiert die aktuelle ECS-World als .kscene (schneller Pfad für die aktuelle Szene).
    [[nodiscard]] bool ExportAsKscene(const std::filesystem::path& outPath);
    // Liest eine editor-.json-Datei, instanziiert in einer temporären World und exportiert .kscene.
    // Berührt weder m_world noch Asset-Pipeline — safe für Batch-Build.
    [[nodiscard]] bool ExportSceneFileAsKscene(const std::filesystem::path& editorJsonPath,
                                               const std::filesystem::path& kscenePath,
                                               const std::string& sceneName);
    [[nodiscard]] std::optional<std::string> MakeKsceneJson(const std::string& json,
                                                            const std::string& sceneName);
    // Exportiert alle nicht-ausgeschlossenen Szenen des Projekts als .kscene (der eigentliche Build).
    [[nodiscard]] bool BuildAllScenes();
    // onFinished (optional, main thread): once the export is complete or failed
    // after it started (build, copy, shader warm-up); not called when it returns false.
    [[nodiscard]] bool ExportProjectBuild(std::function<void(bool ok)> onFinished = {});
    // Calls and clears m_exportFinished.
    void ReportExportFinished(bool ok);
    // Runtime-Build fuer Play/Export: laeuft im Hintergrund, der Editor bleibt bedienbar.
    // onFinished wird im Main-Thread (PollRuntimeBuild) mit dem Ergebnis aufgerufen.
    [[nodiscard]] bool StartRuntimeBuild(const std::filesystem::path& buildDir,
                                         std::function<void(bool ok)> onFinished,
                                         const std::string& scriptTarget = {},
                                         const char* configuration = "Release");
    // Runs prepared processes one after another as the same background job as the
    // build (status bar, Cancel, console). Used for the export's shader warm-up.
    [[nodiscard]] bool StartBuildJob(const std::string& target,
                                     std::vector<engine::app::build::ProcessCommand> commands,
                                     std::function<void(bool ok)> onFinished,
                                     const std::string& message);
    void ActivateBuildJob(std::shared_ptr<RuntimeBuildJob> job,
                          std::function<void(bool ok)> onFinished,
                          const std::string& message);
    // Pro Frame: Build-Ausgabe in die Editor-Konsole, Status fuer die UI, Abschluss.
    void PollRuntimeBuild();
    [[nodiscard]] bool LaunchPlayRuntime(const std::filesystem::path& buildDir);
    // Copies the project assets and krom-project.json into plan.stagingDir.
    [[nodiscard]] bool StageProjectExport(ProjectExportPlan& plan);
    [[nodiscard]] bool FinishProjectExport(const ProjectExportPlan& plan);
    void RefreshBuildExcludeState();
    // Listet alle .json-Dateien in Assets/Scenes/ (ohne Suffix).
    [[nodiscard]] std::vector<std::string> ListEditorScenes() const;
    // Aktualisiert Scene-Management-Felder im EditorFrameCtx (verfügbare + geladene Szenen).
    void RefreshSceneList();
    // Synchronisiert m_loadedSceneNames → EditorFrameContext::loadedEditorScenes.
    void RefreshLoadedScenesState();
    // Synchronisiert m_sceneOrder → EditorFrameContext::sceneOrder.
    void RefreshSceneOrderState();
    // Setzt neue Szenenreihenfolge und speichert sofort in krom-project.json.
    void SetSceneOrder(const std::vector<std::string>& order);
    // Erstellt Standard-Entities (Kamera + Directional Light) in der leeren Welt.
    void CreateDefaultSceneEntities();
    void ApplyDefaultProjectEnvironment(const std::filesystem::path& assetRoot);

    // Play im Editor: dieselbe Spielschleife wie die Runtime (GameSimulation) auf
    // der Editor-Welt. Start legt Szene und Rueckgaengig-Liste beiseite, Stop
    // stellt beides wieder her.
    bool StartEditorPlay();
    // Builds the project's script module when it is out of date (the first half
    // of Play). UpToDate: loaded and current, onBuilt is not called. Building:
    // onBuilt(ok) runs in the main thread when the background build ends.
    enum class ScriptBuildStart { Failed, UpToDate, Building };
    ScriptBuildStart StartProjectScriptBuild(std::function<void(bool ok)> onBuilt);
    bool BeginEditorPlay();
    bool ReloadProjectScriptModule(bool reportMissing = false);
    bool CheckScriptEngineLibraries(std::string& error) const;
    void ReportScriptBuildError(const std::string& error);
    [[nodiscard]] bool RejectUnavailableSdkBuild();
    void PrepareGameUi(renderer::IDevice& device, renderer::FramePipelineCallbacks& callbacks);
    void ConfigureGameUi();
    std::filesystem::path m_uiFontRoot;   // project the default font was chosen for
    // False if Play ran and the scene before Play could not be restored.
    bool StopEditorPlay();
    // Drops the indirect light collected so far (surface cache GI). For hard cuts
    // only (Play, Stop, another scene): it needs its history to be calm.
    void ResetIndirectLight();
    void SetEditorPlayPaused(bool paused);
    // One play frame via GameSimulation::RunFrame (same order as the runtime).
    // editorSync runs right before the TransformSystem.
    void TickEditorPlay(float unscaledDeltaSeconds, const std::function<void()>& editorSync);
    // Bone palettes to the GPU, after the frame's animation and transforms.
    void UploadSkinning();
    [[nodiscard]] engine::gameplay::GameSimulationHooks MakeEditorPlayHooks();
    void ApplyProjectRenderSettings();
    // Project GI values (rendering block) -> live editor state.
    void ApplyProjectGiSettings();
    // One-time move of the GI values of an older editor.settings into the project.
    void MoveEditorGiSettingsToProject();
    // Live render options (not saved): scripts during play and the MCP tools.
    // ApplyProjectRenderSettings brings back the project values.
    [[nodiscard]] engine::script::IRenderSettingsService& LiveRenderSettings();
    EntityID InstantiatePrefabForPlay(std::string_view prefabAssetPath, const math::Vec3& position,
                                      const math::Quat& rotation, const math::Vec3& scale);
    void LoadSceneForPlay(const engine::script::SceneLoadRequest& request);
    // Editor MCP server (KromEditorAppMcp.cpp): starts/stops it from the editor
    // preferences and runs queued tool calls on the main thread.
    void UpdateMcpServer(bool sceneLoading);
    void RegisterMcpTools(engine::mcp::McpServer& server);
    void RegisterMcpAnimationTools(engine::mcp::McpServer& server);
    void RegisterMcpUiTools(engine::mcp::McpServer& server);
    void RegisterMcpParticleTools(engine::mcp::McpServer& server);
    // Pictures that are drawn before the editor UI: canvas of the UI window, ui_preview.
    void PrepareUiPictures(renderer::IDevice& device, renderer::FramePipelineCallbacks& callbacks);
    void DrawUiPictures(const renderer::RGExecContext& execCtx);
    std::weak_ptr<EditorUiPreview> m_uiPreview;   // ui_preview call waiting for its picture
    bool CaptureEditorWindow(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height, std::string& error) const;
    // Assistant window (KromEditorAppAssistant.cpp): Claude Code as a child
    // process that talks to this editor through the MCP server.
    void SetupAssistantCallbacks();
    void UpdateAssistant();
    void UpdateAssistantLogin();
    // Commits the undo transaction that collects one assistant answer's changes.
    void FinishAssistantTransaction();
    bool StartAssistantProcess(std::string& outError);
#endif
    KromEditorAppConfig m_config{};
    renderer::DeviceFactory::Registry m_deviceFactoryRegistry;
    events::EventBus m_eventBus;
    std::unique_ptr<platform::IPlatform> m_platform;
    // Worker pool of the engine. Declared before everything that uses it (renderer,
    // asset pipeline, editor UI, play simulation) so that it is destroyed after them.
    jobs::JobSystem m_jobSystem;
    renderer::PlatformRenderLoop m_renderLoop;
    assets::AssetRegistry m_assetRegistry;
    std::unique_ptr<assets::AssetPipeline> m_assetPipeline;
    renderer::MaterialSystem m_materialSystem;
    ecs::ComponentMetaRegistry m_componentRegistry;
    // Muss laenger leben als World und Registry; Shutdown loest beide vorher ab.
    ScriptModuleHost m_scriptModule;
    std::unique_ptr<ecs::World> m_world;
    TransformSystem m_transformSystem;
    BoundsSystem    m_boundsSystem;
    engine::addons::debug_draw::DebugDrawRenderer m_debugDraw;
    engine::addons::debug_draw::DebugDrawRenderer m_animationPreviewDebugDraw;
    engine::addons::debug_draw::DebugDrawRenderer m_particlePreviewDebugDraw;
    // Partikel-Vorschau im Viewport (laeuft auch ohne Play-Modus).
    engine::particles::ParticleSystem   m_particles;
    engine::particles::ParticleView     m_particleView;
    // Partikel im Game-Reiter (eigene Kamera; Viewport und Game koennen gleichzeitig sichtbar sein).
    engine::particles::ParticleView     m_gameParticleView;
    // UI layouts in the game tab (m_game.Ui(), also outside Play).
    engine::addons::ui::UiRenderer      m_gameUi;
    // Canvas of the UI window.
    engine::addons::ui::UiRenderer      m_uiWindowRenderer;
    bool                                m_uiWindowDraw = false;   // in this frame
    // Separate from m_particles so the copy in the animation window never shows in the scene.
    engine::particles::ParticleSystem   m_animationParticles;
    engine::particles::ParticleView     m_animationParticleView;
    // Particles of the particle window (its simulation is the window's own).
    engine::particles::ParticleView     m_particleWindowView;
    std::unordered_set<EntityID>        m_animationParticleSelection;
    std::unordered_set<EntityID> m_particleSelection;   // Auswahl samt Kindern
    platform::StdTiming m_timing;
    engine::addons::camera::CameraBuildOptions m_cameraOptions{};
    engine::script::ScriptRegistry m_scriptRegistry;
    bool m_engineSchemaRegistered = false;
    bool m_renderFeaturesRegistered = false;
    bool m_forwardPlusActive = false;
    bool m_initialized = false;
    // ImGui retains IniFilename until DestroyContext(), including its final save.
    std::string m_imguiIniPath;
    std::filesystem::path m_lastRuntimeBuildDir;
    std::filesystem::path m_projectRoot;
    std::string           m_projectName;
    std::string           m_projectRuntimeTarget;
    renderer::DeviceFactory::BackendType m_projectBackend = renderer::DeviceFactory::BackendType::Vulkan;
    // Aktiver Szenenname (Dateiname ohne .json). Default: "editor_scene" für
    // Rückwärtskompatibilität mit bestehenden Projekten.
    std::string           m_currentSceneName = "editor_scene";
    // Scene last written as "lastScene" to editor.settings (start scene next time).
    std::string           m_rememberedSceneName;
    // Alle aktuell geladenen Szenen: [0] = primäre, weitere = additiv geladen.
    // Wird mit EditorFrameContext::loadedEditorScenes synchronisiert.
    std::vector<std::string>         m_loadedSceneNames;
    // Szenenreihenfolge für Runtime-Indizierung: Index 0 = LoadScene(1).
    // Persistiert in krom-project.json als "sceneOrder":[...].
    std::vector<std::string>         m_sceneOrder;
    // Szenen die beim Build übersprungen werden; persistiert in krom-project.json.
    std::unordered_set<std::string>  m_buildExcludedScenes;
    ProjectSettings m_projectSettings;
    std::unique_ptr<engine::script::IRenderSettingsService> m_playRenderSettings;
    float m_sceneBackupElapsed = 0.f;
    // shared_ptr: der Worker-Thread haelt den Job, falls der Editor waehrend
    // eines Builds beendet wird (Thread wird dann abgekoppelt).
    std::shared_ptr<RuntimeBuildJob> m_runtimeBuildJob;
    std::function<void(bool ok)> m_exportFinished;   // ExportProjectBuild's onFinished
    // Last export started by the MCP tool project_export (reported by editor_status).
    struct McpExportState { bool running = false; bool finished = false; bool ok = false; std::string folder; };
    McpExportState m_mcpExport;
    // Mouse of the MCP tool viewport_mouse: while active it replaces the real
    // mouse for ImGui (position in ImGui coordinates, buttons left/right/middle).
    struct McpMouseState { bool active = false; float x = 0.f, y = 0.f, wheel = 0.f; bool buttons[3] = {false, false, false}; };
    McpMouseState m_mcpMouse;
    // Set by PollRuntimeBuild right before a job's onFinished: true when the user
    // pressed Cancel, so the callback can say "cancelled" instead of "failed".
    bool m_buildJobCancelled = false;

#ifdef KROM_EDITOR_HAS_IMGUI
    renderer::addons::editor::EditorState       m_editorState;
    renderer::addons::editor::AssetBrowserState m_assetBrowserState;
    std::unique_ptr<renderer::addons::editor::EditorFrameContext> m_editorFrameCtx;
    std::shared_ptr<renderer::addons::gtao::GtaoGpuResources>    m_gtaoResources;
    std::shared_ptr<renderer::addons::ssr::SsrGpuResources>      m_ssrResources;
    std::shared_ptr<renderer::addons::hiz::HiZResources>         m_hizResources;
    std::shared_ptr<renderer::addons::contact_shadow::ContactShadowGpuResources> m_contactShadowResources;
    std::shared_ptr<renderer::addons::scene_bvh::SceneBvhResources> m_sceneBvhResources;
    std::shared_ptr<renderer::addons::surface_cache::SurfaceCacheGpuResources> m_surfaceCacheResources;
    std::shared_ptr<renderer::addons::radiance_cascades::RadianceCascadesResources> m_radianceCascades;
    // Shadow resolution and filter of the quality level; read by the shadow add-on every frame.
    std::shared_ptr<addons::shadow::ShadowQualitySettings> m_shadowQuality =
        std::make_shared<addons::shadow::ShadowQualitySettings>();
    // Reflection probes: runtime of the probe feature and the capture in flight.
    std::shared_ptr<engine::addons::probes::ProbeRuntime> m_probeRuntime;
    std::unique_ptr<engine::addons::probes::ProbeCapture> m_probeCapture;
    // Queue of (probe, pass): pass 1 global IBL only, pass 2 lit by the probes.
    std::vector<std::pair<EntityID, int>> m_probeBakeQueue;
    EntityID m_probeBakeInFlight = NULL_ENTITY;
    // Read every frame by the forward tonemap pass; filled from EditorState::tonemap.
    std::shared_ptr<renderer::addons::forward::TonemapSettings>  m_tonemapSettings =
        std::make_shared<renderer::addons::forward::TonemapSettings>();
    // Measured automatic exposure (shown in the Inspector) and scene-load reset.
    std::shared_ptr<renderer::addons::forward::AutoExposureStatus> m_autoExposureStatus =
        std::make_shared<renderer::addons::forward::AutoExposureStatus>();
    std::shared_ptr<renderer::addons::forward::MsaaSettings>     m_msaaSettings =
        std::make_shared<renderer::addons::forward::MsaaSettings>();
    // Post-process AA after tonemapping; filled from EditorState::postAA.
    std::shared_ptr<renderer::addons::forward::PostAASettings>   m_postAASettings =
        std::make_shared<renderer::addons::forward::PostAASettings>();
    // BRDF options of the PBR shaders; filled from EditorState::shading.
    std::shared_ptr<renderer::addons::forward::ShadingSettings>  m_shadingSettings =
        std::make_shared<renderer::addons::forward::ShadingSettings>();
    [[nodiscard]] float EffectiveMeshLodPixels() const;
    static constexpr float kDefaultMeshLodPixels = 0.75f;
    float m_meshLodErrorPixels = kDefaultMeshLodPixels;
    float m_lastMeshLodPixels = kDefaultMeshLodPixels;
    std::shared_ptr<renderer::addons::forward::GpuDrawSettings>  m_gpuDrawSettings =
        std::make_shared<renderer::addons::forward::GpuDrawSettings>();
    RenderTargetHandle                          m_previewRT;
    RenderTargetHandle                          m_materialPreviewRT;
    RenderTargetHandle                          m_prefabPreviewRT;
    RenderTargetHandle                          m_animationPreviewRT;
    void*                                       m_animationPreviewTextureId = nullptr;
    std::array<EntityID, 3>                     m_animationPreviewLights{NULL_ENTITY, NULL_ENTITY, NULL_ENTITY};
    RenderTargetHandle                          m_particlePreviewRT;
    void*                                       m_particlePreviewTextureId = nullptr;
    std::array<EntityID, 3>                     m_particlePreviewLights{NULL_ENTITY, NULL_ENTITY, NULL_ENTITY};
    renderer::EnvironmentHandle                 m_editorEnvironmentHandle = renderer::EnvironmentHandle::Invalid();
    // Gecachter Mesh-Handle für das Kamera-Gizmo — wird beim ersten EnsureCameraGizmos()
    // gesetzt und danach wiederverwendet (kein erneuter ImportBundle-Aufruf).
    MeshHandle                                  m_cameraGizmoMeshHandle;
    // World and structure version EnsureCameraGizmos last ran for: cameras and
    // gizmos change only with entities or components, so it skips otherwise.
    const ecs::World*                           m_cameraGizmoWorld = nullptr;
    uint64_t                                    m_cameraGizmoStructure = 0u;
    // camera.glb could not be imported: the structure is not taken as done, the
    // import is tried again from this time on (not every frame), warned once.
    bool                                        m_cameraGizmoImportFailed = false;
    std::chrono::steady_clock::time_point       m_cameraGizmoImportRetryAt{};
    MeshHandle                                  m_materialPreviewSphereMeshHandle;
    EntityID                                    m_materialPreviewEntity = NULL_ENTITY;
    EntityID                                    m_materialPreviewGround = NULL_ENTITY;
    std::array<EntityID, 1>                     m_materialPreviewLights{NULL_ENTITY};
    std::array<EntityID, 3>                     m_prefabPreviewLights{NULL_ENTITY, NULL_ENTITY, NULL_ENTITY};
    std::array<EntityID, 3>                     m_assetThumbnailLights{NULL_ENTITY, NULL_ENTITY, NULL_ENTITY};
    std::vector<EntityID>                       m_assetThumbnailEntities;
    RenderTargetHandle                          m_activeAssetThumbnailRT = RenderTargetHandle::Invalid();
    std::filesystem::path                       m_activeAssetThumbnailPath;
    math::Vec3                                  m_activeAssetThumbnailCenter{0.f, 0.f, 0.f};
    math::Vec3                                  m_activeAssetThumbnailEyeOffset{};
    bool                                        m_activeAssetThumbnailIsMaterial = false;
    void*                                       m_previewTextureId = nullptr;
    void*                                       m_materialPreviewTextureId = nullptr;
    void*                                       m_prefabPreviewTextureId   = nullptr;
    // Vorschaubilder, die gerade gerendert wurden: im naechsten Frame
    // zuruecklesen und in .krom/thumbnails speichern (Schluessel wie im Browser).
    std::vector<std::string>                    m_pendingThumbnailSaves;
    uint32_t                                    m_previewSampler = UINT32_MAX;
    std::unordered_map<uint32_t, void*>         m_editorTextureIdCache;
    // Set when the UI pass called ImGui::Render() during this tick; secondary
    // viewports (detached OS windows) are drawn after the frame was presented.
    bool                                        m_imguiFrameRendered = false;
    // Viewport-Panel (Editor-Kamera) und Game-Reiter (Spielkamera).
    PanelTarget                                 m_sceneView;
    PanelTarget                                 m_gameView;
    PanelTarget                                 m_uiWindowView;
    engine::gameplay::GameSimulation            m_game;
    // Created on first play frame; same animation step as the runtime.
    std::unique_ptr<engine::addons::animation::AnimationSystem> m_playAnimation;
    // Uploads bone palettes to SkinComponent::gpuBuffer every frame (edit mode:
    // bind pose, play: animated pose); released on Shutdown before the device.
    std::unique_ptr<engine::addons::animation::SkinningSystem>  m_skinning;
    engine::script::PrefabInstantiateFn         m_playInstantiatePrefab;
    bool                                        m_playActive = false;
    bool                                        m_playPaused = false;
    bool                                        m_playQuit = false;
    engine::script::ISprite2DService*           m_playSprites2D = nullptr;   // 2D of the scripts in Play
    std::unique_ptr<engine::mcp::McpServer>     m_mcpServer;
    uint16_t                                    m_mcpPort = 0u;       // port of the running server
    bool                                        m_mcpStartFailed = false;
    std::atomic<uint32_t>                       m_mcpGpuTimingUsers{0u}; // frame_stats calls measuring GPU passes
    std::atomic<uint32_t>                       m_mcpMeshletStatsUsers{0u}; // MCP calls reading meshlet counters
    std::shared_ptr<McpTimelineHub>             m_mcpTimelineHub;            // created by the first gpu_timeline call
    void ProcessMcpTimelineReleases();   // main thread, once per frame (KromEditorAppMcp.cpp)
    double                                      m_platformWindowsMs = 0.0;   // detached editor windows, last frame
    uint32_t                                    m_platformWindowCount = 0u;
    uint64_t                                    m_mcpFrameIndex = 0u;
    std::unique_ptr<IAssistantBackend>          m_assistantProcess;   // Claude Code or OpenAI-compatible
    std::unique_ptr<AssistantProcess>           m_assistantLogin;     // `claude auth login`
    std::future<int>                            m_assistantAuthCheck; // `claude auth status`: 1, 0, -1
    std::chrono::steady_clock::time_point       m_assistantAuthPollAt{};
    bool                                        m_assistantLoggingOut = false;
    bool                                        m_assistantTransactionOpen = false;
    int                                         m_assistantBackendKind = 0; // backend of m_assistantProcess
#endif
};

[[nodiscard]] renderer::DeviceFactory::BackendType SelectAppBackend();
[[nodiscard]] const char* BackendDisplayName(renderer::DeviceFactory::BackendType backend) noexcept;

} // namespace engine::app
