#pragma once

#include "renderer/RenderFeatureInterfaces.hpp"
#include "renderer/RenderFeatureDataViews.hpp"
#include "renderer/RenderFrameTypes.hpp"
#include "renderer/GpuPassProfiler.hpp"
#include "renderer/IDevice.hpp"
#include "renderer/Environment.hpp"
#include "ecs/World.hpp"
#include "renderer/MaterialSystem.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Types.hpp"
#include "core/Math.hpp"
#include "core/ProjectSettings.hpp"
#include "addons/editor/EditorAssistant.hpp"
#include "addons/editor/EditorPreferences.hpp"
#include "jobs/JobSystem.hpp"
#include "addons/script/ScriptRegistry.hpp"
#include "addons/gtao/GtaoPass.hpp"
#include "addons/particles/ParticleComponents.hpp"
#include "addons/forward/ForwardTonemap.hpp"
#include "addons/forward/ForwardAntiAliasing.hpp"
#include "addons/forward/ForwardShading.hpp"
#include <array>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace engine::renderer { class ICommandList; }
namespace engine::assets { class AssetPipeline; }
namespace engine::addons::debug_draw { class DebugDrawRenderer; }

namespace engine::addons::ui { class UiSystem; }

namespace engine::renderer::addons::editor {

struct AssetBrowserState;
using EditorEntityId = uint64_t;

struct EditorCameraState
{
    math::Vec3 position  = {0.f, 2.f, 10.f};
    float      pitchDeg  = -10.f;
    float      yawDeg    = 0.f;
    float      moveSpeed = 50.f;
    float      fovDeg    = 60.f;
    float      nearPlane = 0.05f;
    float      farPlane  = 2000.f;
};

enum class EditorTransformSpace : uint8_t
{
    Local = 0,
    World
};

enum class GizmoMode : uint8_t { Position = 0, Rotation, Scale, Select };

inline constexpr float kEditorMenuHeight = 24.f;
inline constexpr float kEditorToolbarHeight = 40.f;
inline constexpr float kEditorTopHeight = kEditorMenuHeight + kEditorToolbarHeight;

// Raster-Snapping beim Ziehen der Gizmos (Unreal-Toolbar / Unity-Increment-Snap).
// Strg waehrend des Ziehens kehrt den jeweiligen Schalter voruebergehend um.
struct EditorSnapSettings
{
    bool  moveEnabled   = false;
    float moveStep      = 0.5f;    // Meter
    bool  rotateEnabled = false;
    float rotateStepDeg = 15.f;
    bool  scaleEnabled  = false;
    float scaleStep     = 0.1f;
    bool  showGrid      = true;    // Bodenraster (y = 0) im Viewport
};

// Gibt an, wie das aktuell selektierte Objekt ausgewählt wurde.
// Viewport = nur die angeklickte Entity transformieren (Kinder bleiben in World-Space).
// Outliner = Parent + alle Kinder transformieren (bisheriges Verhalten).
enum class SelectionSource : uint8_t { Outliner = 0, Viewport };

enum class EditorMaterialTemplate : uint8_t
{
    PbrLit    = 0,
    Unlit     = 1,
    LegacyLit = 2,
    Custom    = 3   // Eigener VS+FS — Shader-Pfade in MaterialAsset::vertexShaderPath/fragmentShaderPath
};

struct EditorAsyncMaterialLoadResult
{
    std::string           normalizedPath;
    assets::MaterialAsset asset;
};

struct EditorWindowPlacement
{
    bool maximized = false;
    bool restorePending = false;
    math::Vec2 normalPosition{};
    math::Vec2 normalSize{};
    uint32_t viewportId = 0;
    uint32_t dockId = 0;
};

enum class ViewActivity { Realtime, Interactive, Idle };

struct ViewSchedule
{
    bool enabled = false;
    bool reused = false;
    const char* reason = "disabled";
    ViewActivity activity = ViewActivity::Realtime;
    double settleUntil = 0, refreshAt = 0;
    uint64_t previous = 0;

    bool Reuse(double time, uint64_t signature, bool interacting, bool realtime)
    {
        if (!enabled || realtime)
        {
            activity = ViewActivity::Realtime;
            return false;
        }
        if (activity == ViewActivity::Realtime || interacting || previous != signature)
        {
            previous = signature;
            settleUntil = time + 0.35;
            refreshAt = settleUntil + 0.5;
        }
        activity = time < settleUntil ? ViewActivity::Interactive : ViewActivity::Idle;
        if (activity != ViewActivity::Idle) return false;
        if (time < refreshAt) return true;
        refreshAt = time + 0.5; // Backstop for asynchronous external updates.
        return false;
    }
};

struct EditorState
{
    ViewSchedule viewSchedule;
    ViewMaterialOverride hoverMaterial{};
    EntityID               selectedEntity              = NULL_ENTITY;
    // Referenz im Inspector angeklickt: Hierarchie oeffnen und zum Objekt scrollen.
    EntityID               hierarchyRevealEntity       = NULL_ENTITY;
    bool                   hierarchyRevealFocus        = false;
    EntityID               hierarchyHighlightedEntity  = NULL_ENTITY;
    // Project editor settings: scene name -> persistent entity GUID -> foldout state.
    std::map<std::string, std::map<std::string, bool>> hierarchyOpenStates;
    // Stable identities for history and UI, bound to the currently live entities.
    std::unordered_map<uint32_t, EditorEntityId> stableEntityIds;
    std::unordered_map<EditorEntityId, EntityID> entitiesByStableId;
    EditorEntityId         nextStableEntityId = 1;
    std::string            selectedMaterialAssetPath;
    std::string            selectedPrefabAssetPath;
    std::string            selectedMaterialAssetNameDraft;
    std::string            pendingOpenMaterialAssetPath;
    std::string            queuedMaterialAssetPath;
    std::future<jobs::ValueResult<EditorAsyncMaterialLoadResult>> materialAssetLoadFuture;
    bool                   materialAssetLoadInFlight   = false;
    assets::MaterialAsset  selectedMaterialAssetData;
    bool                   selectedMaterialAssetLoaded = false;
    bool                   selectedMaterialAssetDirty  = false;
    // State before the running material edit; becomes one undo step when it ends.
    assets::MaterialAsset  materialEditBaseline;
    std::string            materialEditPath;
    bool                   materialEditPending         = false;
    bool                   materialWindowOpen         = false;
    bool                   materialWindowFocusRequest = false;
    bool                   animationWindowOpen        = false;
    bool                   controllerWindowOpen       = false;
    bool                   uiWindowOpen               = false;
    bool                   particleWindowOpen         = false;
    EditorWindowPlacement  materialWindowPlacement;
    EditorWindowPlacement  animationWindowPlacement;
    EditorWindowPlacement  controllerWindowPlacement;
    EditorWindowPlacement  uiWindowPlacement;
    EditorWindowPlacement  particleWindowPlacement;
    EditorWindowPlacement  profilerWindowPlacement;
    bool                   animationPreviewActive     = false;
    math::Vec3             animationPreviewEye{0.f, 1.f, 3.f};
    math::Vec3             animationPreviewTarget{0.f, 1.f, 0.f};
    float                  animationPreviewFar        = 100.f;
    float                  animationPreviewAspect     = 1.f;
    float                  animationPreviewFovDeg     = 35.f;
    float                  animationPreviewNear       = 0.02f;
    math::Vec3             animationPreviewGridCamera{0.f, 1.f, 3.f};
    // Camera of the particle window's preview (set while it is drawn).
    bool                   particlePreviewActive      = false;
    math::Vec3             particlePreviewEye{0.f, 1.f, 6.f};
    math::Vec3             particlePreviewTarget{0.f, 1.f, 0.f};
    float                  particlePreviewFar         = 2000.f;
    float                  particlePreviewAspect      = 1.f;
    float                  particlePreviewFovDeg      = 35.f;
    float                  particlePreviewNear        = 0.02f;
    bool                   particlePreviewLight       = false;   // light gray instead of dark background
    float                  gizmoScaleFactor           = 1.f;
    bool                   viewportOrthographic       = false;
    // 2D view: orthographic from the front (looking along -z), pan and zoom
    // instead of flying. Changes only the editor view, never the scene.
    bool                   viewport2D                 = false;
    // World units of one virtual pixel of the 2D camera (set by the 2D addon each
    // frame); in the 2D view moved objects snap to it. 0 = no 2D camera.
    float                  viewport2DPixelStep = 0.f;
    EditorCameraState      viewport3DCamera;           // restored when leaving 2D
    bool                   viewport3DOrthographic     = false;
    float                  viewport3DOrthoDistance    = 10.f;
    const char*            viewportViewName           = nullptr;
    float                  viewportOrthoDistance      = 10.f;
    float                  viewportPerspectiveFov     = 60.f;
    float                  viewportPerspectiveNear    = 0.05f;
    float                  viewportPerspectiveFar     = 2000.f;
    std::string            materialShaderDraft;
    std::string            materialShaderDraftAsset;
    int                    materialShaderDraftLanguage = 0;
    bool                   materialShaderDraftError    = false;
    float                  materialPreviewPitchDeg    = 2.5f;
    float                  materialPreviewYawDeg      = 25.f;
    float                  materialPreviewDistance    = 4.05f;
    EntityID pinnedCamera = NULL_ENTITY;
    bool cameraGuides = false;
    std::optional<EditorCameraState> previousView;
    std::array<std::optional<EditorCameraState>, 3> bookmarks;
    bool                   cameraPreviewWindowOpen    = false;
    EntityID               cameraPreviewLastAutoOpenSelection = NULL_ENTITY;
    AssetBrowserState*     assetBrowser                = nullptr;

    // ── Prefab-Editor ─────────────────────────────────────────────────────────
    bool        prefabEditorOpen           = false;
    std::string prefabEditorAssetPath;     // absoluter Pfad zur offenen .prefab-Datei
    std::string prefabModePath;            // Prefab-Modus: absoluter Pfad (leer = Szene)
    bool        prefabModeReadOnly = false; // Modell-Ansicht: nur anschauen, nicht speichern
    bool        prefabEditorDirty         = false;  // ungespeicherte Aenderungen
    // Orbit-Kamera fuer Prefab-Vorschau
    float       prefabPreviewPitchDeg     = 15.f;
    float       prefabPreviewYawDeg       = -30.f;
    float       prefabPreviewDistance     = 5.f;
    // Root-Entity der Preview-Instanz im Welt-Raum (getaggt mit PrefabEditorPreviewTag)
    EntityID    prefabPreviewRootEntity   = NULL_ENTITY;
    // Berechnetes Zentrum der Prefab-Bounding-Box (Kamera-LookAt-Ziel)
    math::Vec3  prefabPreviewCenter       = {0.f, 0.f, 0.f};
    // Berechneter Radius der Bounding-Sphere (fuer automatische Kamera-Distanz)
    float       prefabPreviewBoundsRadius = 1.f;
    std::string            activeTextureParamName      = "albedo";
    std::string            environmentTexturePath;
    float                  environmentIntensity        = 0.2f;
    bool                   environmentEnableIBL        = false;  // IBL-Beleuchtung (Irradiance/Prefilter)
    bool                   environmentRemoveSunFromLighting = true;
    float                  environmentRotationDeg      = 0.f;    // yaw of the HDR sky
    bool                   showSkyboxBackground        = false;  // Skybox-Cubemap als sichtbarer Hintergrund
    std::array<float, 4>   backgroundColor             = {0.0f, 0.0f, 0.0f, 1.0f};
    math::Vec3             ambientColor                = {0.06f, 0.06f, 0.08f};
    math::Vec3             ambientColorGround          = {0.01f, 0.01f, 0.02f};
    float                  ambientIntensity            = 1.0f;

    enum class AmbientSource : uint8_t { Skybox = 0, Gradient = 1, Color = 2 };
    AmbientSource          ambientSource               = AmbientSource::Color;
    // GTAO radius/intensity/bias from the project settings, handed to the
    // GTAO add-on every frame.
    renderer::addons::gtao::GtaoSettings gtaoSettings;
    uint32_t               editorDebugFlags            = 0u;
    EditorTransformSpace   transformSpace              = EditorTransformSpace::Local;
    EntityID               rotationEditEntity          = NULL_ENTITY;
    EditorTransformSpace   rotationEditSpace           = EditorTransformSpace::Local;
    math::Vec3             rotationEditEuler           = {0.f, 0.f, 0.f};
    math::Quat             rotationEditQuat            = {0.f, 0.f, 0.f, 1.f};
    bool                   rotationEditActive          = false;
    bool                   rotationEditInitialized     = false;
    EditorMaterialTemplate newMaterialTemplate         = EditorMaterialTemplate::PbrLit;
    EditorCameraState      editorCamera;
    bool                   closeConfirmOpen            = false;
    bool                   closeSaveFailed             = false; // close dialog: saving failed, ask again
    bool                   deleteConfirmOpen           = false;
    bool                   createProjectDialogOpen     = false;
    bool                   openProjectDialogOpen       = false;
    bool                   settingsWindowOpen          = false;
    bool                   cameraSettingsOpen          = false;
    EditorPreferences      editorPreferences;
    std::string            pendingLayoutIni;
    bool                   projectSettingsScenePage     = false;
    std::array<char, 512>  codeEditorExecutableBuffer  = {};
    std::array<char, 512>  codeEditorArgumentsBuffer   = {"\"{file}\""};

    std::unordered_map<std::string, engine::script::ScriptFieldValue> runtimeScriptFieldValues;
    std::string            runtimeStateFilePath;
    std::string            runtimeStateLastError;
    double                 runtimeStatePollTimer       = 0.0;
    std::filesystem::file_time_type runtimeStateLastWriteTime{};

    // Console-Log-Puffer (Ring-Buffer, max 512 Einträge)
    struct LogEntry
    {
        engine::LogLevel level;
        std::string      message;
    };
    std::vector<LogEntry> consoleLogs;
    bool                  consoleScrollToBottom = true;
    bool                  consoleAutoScroll     = true;
    bool                  consoleFocusRequest   = false;
    bool                   newSceneDialogOpen          = false;
    std::array<char, 64>   newSceneNameBuffer          = {};
    std::string            newSceneTargetDir           = {}; // leer = Standard Assets/Scenes/
    int                    projectBackendSelection     = 0;
    std::array<char, 128>  projectNameBuffer           = {"MyProject"};
    std::array<char, 512>  projectParentDirBuffer      = {};
    std::array<char, 512>  projectOpenPathBuffer       = {};
    std::string            pendingStartProjectFile;

    // OBB-Handle-Drag & Hover (beide Phasen: DrawLightDebugLines + DrawEditorPanels)
    int          obbHoveredFace     = -1;   // vom letzten ImGui-Frame; DrawOBBDebugLines liest das
    int          obbDragFaceIdx     = -1;   // -1 = kein aktiver Drag
    bool         extensionOwnsMouse = false; // an extension handle (IEditorExtension::UpdateViewportInput) has the mouse
    float        obbDragDepth       = 1.f;  // Welt-Tiefe des Face-Centers beim Drag-Start
    math::Vec2   obbDragStartMouse  = {};   // Mausposition beim Drag-Start (Screen-Pixel)
    float        obbDragStartExtent = 0.f;  // halfExtents[axis] beim Drag-Start
    float        obbDragStartCenter = 0.f;  // centerOffset[axis] beim Drag-Start
    // Form der ColliderComponent, die im Inspector aufgeklappt ist; ist es eine
    // Box, bekommt sie im Viewport die Ziehgriffe.
    int          colliderEditShape  = 0;

    // Snap-Achsen-Erkennung
    math::Vec3   snapLastPos        = {};
    int          snapAxis           = -1;   // -1=alle, 0=X, 1=Y, 2=Z

    // Transform-Gizmo (3D-Pfeile zum Verschieben)
    int          gizmoHoveredAxis    = -1;  // -1=keiner, 0=X, 1=Y, 2=Z
    int          gizmoDragAxis       = -1;
    math::Vec3   gizmoDragStartPos   = {};
    math::Vec2   gizmoDragStartMouse = {};
    float        gizmoDragDepth      = 1.f;
    // Screen-Space-Achsrichtung eingefroren beim Drag-Start (verhindert Perspektiv-Jitter)
    float        gizmoDragSnx        = 1.f;
    float        gizmoDragSny        = 0.f;
    // Nach G-Snap: Bewegung gesperrt bis Maus losgelassen
    bool         snapMoveLocked      = false;

    // Gizmo-Modus: Position (Pfeile) oder Rotation (Ringe)
    GizmoMode    gizmoMode           = GizmoMode::Position;
    EditorSnapSettings snap;

    // Woher kam die letzte Selektion (Viewport-Klick oder Outliner-Klick).
    SelectionSource selectionSource = SelectionSource::Outliner;

    // Multi-Selektion (STRG+Klick)
    // Entities bleiben unter ihren Original-Parents — kein Reparenting.
    // Der Gizmo arbeitet am virtuellen Pivot (Mittelpunkt aller ausgewählten Entities).
    std::vector<EntityID>  multiSelection;
    // Viewport: alle Partikel-Emitter abspielen statt nur der Auswahl (und ihrer Kinder).
    bool                   playAllParticles = false;
    // Viewport: Symbole fuer Licht, Partikel und Audio anzeigen (und anklickbar machen).
    bool                   showEditorIcons = true;
    // Viewport: open the camera preview automatically when a camera is selected.
    bool                   showCameraPreview = true;
    math::Vec3             multiSelectionPivot = {0.f, 0.f, 0.f};
    // Weltpositionen + Rotationen aller Entities beim Gizmo-Drag-Start (Index = multiSelection-Index)
    std::vector<math::Vec3> multiSelectionDragStartPositions;
    std::vector<math::Quat> multiSelectionDragStartRotations;
    std::vector<math::Vec3> multiSelectionDragStartScales;

    // Rotations-Gizmo-Drag
    int          rotGizmoHoveredAxis    = -1;
    int          rotGizmoDragAxis       = -1;  // 0/1/2 = Ring, 3 = Trackball (Sphere)
    math::Quat   rotGizmoDragStartQuat  = {0.f, 0.f, 0.f, 1.f};
    math::Vec3   rotGizmoDragWorldAxis  = {0.f, 1.f, 0.f};
    float        rotGizmoDragStartAngle = 0.f;
    math::Vec2   rotGizmoDragScreenCenter = {};
    // Trackball (Sphere): Kamera-Achsen beim Drag-Start eingefroren
    math::Vec3   rotGizmoDragCamRight   = {1.f, 0.f, 0.f};
    math::Vec3   rotGizmoDragCamUp      = {0.f, 1.f, 0.f};
    math::Vec2   rotGizmoDragStartMouse = {};

    // Scale-Gizmo-Drag
    int          sclGizmoHoveredAxis    = -1;
    int          sclGizmoDragAxis       = -1;
    math::Vec3   sclGizmoDragStartScale = {1.f, 1.f, 1.f};
    math::Vec2   sclGizmoDragStartMouse = {};
    float        sclGizmoDragSnx        = 1.f;
    float        sclGizmoDragSny        = 0.f;

    // Bekannte Tags — wird durch Eingabe erweitert, Eintraege koennen geloescht werden
    std::vector<std::string> knownTags = { "Untagged", "Player", "Enemy", "Ground", "Trigger" };

    // Editierbare Layer-Namen (Index 0..31)
    // Index 0 und 1 sind reserviert (Default, EditorGizmo), ab 2 frei benennbar.
    std::array<std::string, 32> layerNames = {{
        "Default", "EditorGizmo", "Transparent", "UI",
        "User0", "User1", "User2", "User3",
        "","","","","","","","","","","","","","","","","","","","","","","",""
    }};
    bool layerNamesWindowOpen = false;
    float perfOverlayX = 1.f; // normalized travel within the active viewport
    float perfOverlayY = 1.f;
    bool showPerfOverlay      = false;
    bool showOcclusionStats   = false;   // optional candidates and occlusion phases
    bool showMeshletStats     = false;   // optional GPU counters in the FPS overlay
    bool showSelectionOutline = true;
    // Live render values, handed to the renderer every frame. Operator, MSAA,
    // specular occlusion and the BRDF options come from the
    // project settings (ProjectSettings::rendering) and are edited there; during
    // play scripts may change them. The exposure is saved in the scene's
    // environment block.
    renderer::addons::forward::TonemapSettings tonemap{};
    uint32_t msaaSamples = 1u;   // 1 = off, 2, 4
    renderer::addons::forward::PostAAMode postAA = renderer::addons::forward::PostAAMode::Off;
    bool     specularOcclusion = true;
    renderer::addons::forward::ShadingSettings shading{ true, true, true, true, true };
    // Screen-space reflections (project settings, SSR add-on).
    bool     ssrEnabled = true;
    float    ssrIntensity = 1.0f;
    float    ssrMaxRoughness = 0.6f;
    float    ssrMaxDistance = 30.0f;
    float    ssrThickness = 0.3f;
    bool     ssrRayTraced = false;
    bool     ssrHiZTrace = false;   // SSR trace mode Hi-Z instead of linear
    // Reflection probes: debug view (viewport setting, not saved).
    uint32_t probeDebugView = 0u;
    // Surface cache GI test (doc/PLAN_GI.md, packages 2-4): trace kernel, radiance
    // cache, shading, debug views and measuring mode. Viewport setting, not
    // saved, off by default.
    bool     surfaceCacheEnabled = false;
    uint32_t surfaceCacheDebugView = 0u;   // SurfaceCacheDebugView
    // Hi-Z pyramid debug view (addons/hiz): viewport setting, not saved.
    bool     hizDebugView = false;
    int      hizDebugMip = 0;
    int      hizDebugChannel = 0;          // 0 = nearest, 1 = farthest
    // GPU-driven drawing (addons/forward/GpuDrawSettings.hpp): viewport settings, not saved.
    bool     gpuIndirectOpaque = false;    // debug: opaque items through DrawIndexedIndirect
    bool     gpuOcclusion = false;         // GPU occlusion culling of the main views
    bool     gpuOcclusionFreeze = false;   // debug: keep the visible set of the moment
    bool     gpuMeshletCulling = false;    // second stage of the occlusion culling: per meshlet
    bool     surfaceCacheApply = true;     // the PBR shaders take the cache as indirect diffuse light
    bool     surfaceCacheMovingReceiversOnly = false;
    bool     surfaceCacheFarShadows = true;    // sun shadows beyond the cascades from rays (surface_cache_far_shadow.hlsl)
    bool     surfaceCacheFast = false;         // fewer GI rays, spread over two frames (SurfaceCacheSettings::fast)
    bool     surfaceCacheFinalGather = true;   // the image gathers its light with rays (off: reads the cache at the pixel)
    int      surfaceCacheGatherHistory = 20;   // frames a pixel of the final gather averages over (4..63)
    int      surfaceCacheQuality = 0;          // 0 = high (a screen probe per 16 pixels), 1 = very high (per 8 pixels)
    bool     radianceCascades = true;          // the radiance cascades add-on gathers (off: the screen probes of the final gather)
    float    radianceCascadesSpacing = 0.25f;  // m between its finest probes
    bool     radianceCascadesAdaptive = false; // half of its rays go where the light comes from (adaptiveHemisphere)
    int      radianceCascadesRayDivisor = 1;   // with it: 1 all rays, 2 half, 4 a quarter
    float    surfaceCacheStrength = 1.0f;  // 0 = probe/IBL, 1 = GI, > 1 exaggerates the difference
    float    surfaceCacheOverlay = 1.0f;
    float    surfaceCacheDistance = 50.0f;
    int      surfaceCacheRayBudgetK = 128;   // thousands of cache rays per frame
    float    surfaceCacheRayLength = 0.0f;   // 0 = unbounded
    float    surfaceCacheCellSize = 0.5f;
    int      surfaceCacheHistory = 256;      // sample weight cap of a cell
    // Probe bake passes (1 or 2), saved in the environment block.
    uint32_t probeBakePasses = 2u;
    // Window "Profiler" (EditorProfilerWindow.cpp).
    bool     showProfiler      = false;
    // Set by the window each frame: its GPU section is visible. The GPU pass
    // measurement runs only while this is true. Not saved.
    bool     profilerGpuTiming = false;
    // Open sections and options of the window (bits in EditorProfilerWindow.cpp).
    uint32_t profilerSections  = 0x0Fu;
    // Window "Assistant" (EditorAssistantWindow.cpp): chat with Claude Code.
    bool                  showAssistant = false;
    AssistantChatState    assistant;
    EditorWindowPlacement assistantWindowPlacement;
};

// Background shader compiles of the renderer (ShaderCompileProgress), copied
// by the app every frame for the status bar.
struct EditorShaderCompileStatus
{
    uint32_t completed = 0u;
    uint32_t total = 0u;
    uint32_t running = 0u;
    std::string shaderName;
    std::string defines;
    [[nodiscard]] bool Active() const noexcept { return total > completed; }
};

struct EditorFrameContext
{
    std::array<double, 6> appCpuTimings{};
    double overlayCpuMs = -1.0;   // completed editor frame, excluding backend begin and present
    double                 editorUiMs = 0.0;   // CPU time of the editor UI panels in the last frame
    ecs::World&            world;
    MaterialSystem&        materials;
    assets::AssetRegistry& registry;
    EditorState&           state;
    jobs::JobSystem*       jobSystem = nullptr;
    assets::AssetPipeline* assetPipeline = nullptr;
    assets::ShaderTargetProfile shaderTarget = assets::ShaderTargetProfile::Generic;
    bool                   forwardPlusActive = false;
    float                  deltaSeconds  = 0.f;
    std::function<void*(EntityID)> cameraPreviewTexture;
    std::function<void*()> materialPreviewTexture;
    std::function<void*(TextureHandle)> editorTextureId;
    RenderTargetHandle previewRT;
    uint32_t           previewWidth  = 320u;
    uint32_t           previewHeight = 180u;
    RenderTargetHandle materialPreviewRT;
    uint32_t           materialPreviewWidth  = 256u;
    uint32_t           materialPreviewHeight = 256u;
    std::function<void*()> animationPreviewTexture;
    std::function<void*()> particlePreviewTexture;
    std::function<void*()> prefabPreviewTexture; // ImGui-Texture-ID fuer Prefab-Vorschau
    RenderTargetHandle prefabPreviewRT;
    uint32_t           prefabPreviewWidth  = 512u;
    uint32_t           prefabPreviewHeight = 512u;
    engine::addons::debug_draw::DebugDrawRenderer* debugDraw = nullptr;
    bool                   drawingAnimationPreviewGizmos = false;
    std::function<void()> requestClose;
    std::function<bool()> saveScene;
    std::function<bool()> loadScene;
    std::function<bool()> saveProject;
    std::function<bool()> saveEditorSettings;
    std::function<bool(const std::string&)> loadProject;
    std::function<bool(const std::string&, const std::string&, renderer::DeviceFactory::BackendType)> createProject;
    renderer::DeviceFactory::BackendType projectBackend = renderer::DeviceFactory::BackendType::Vulkan;
    std::function<void(renderer::DeviceFactory::BackendType)> setProjectBackend;
    ProjectSettings projectSettings;
    std::optional<bool> meshLodPreview; // only while editing the project settings draft
    std::function<void()> resetProjectSettingsDraft;
    std::function<bool(const ProjectSettings&)> saveProjectSettings;
    std::function<void()> syncSceneState;
    std::function<bool(const std::string&, float, bool, bool, float)> setEditorEnvironment;
    std::function<void()> clearEditorEnvironment;
    std::function<void(const math::Vec3&, float)> setEditorAmbientLight;
    std::function<void(const std::array<float, 4>&)> setEditorBackgroundColor;
    std::function<void(const renderer::addons::gtao::GtaoSettings&)> setGtaoSettings;
    // Reflection probes: file path for a probe id in the current scene, and a
    // bake request (the app captures the six views in its next frame).
    std::function<std::string(uint64_t probeId)> reflectionProbeDataPath;
    std::function<void(EntityID)> bakeReflectionProbe;
    // 0 not baked, 1 baked and current, 2 outdated (scene changed since), 3 baking.
    std::function<int(EntityID)> reflectionProbeStatus;
    // Bakes every probe of the scene (two passes, one probe per frame).
    std::function<void()> bakeAllReflectionProbes;
    std::function<void(uint32_t)> setEditorDebugFlags;
    // Partikel-Vorschau eines Emitters von vorn starten (Burst erneut).
    // Assistant window. assistantUnavailable returns why a message cannot be sent
    // (empty = ready); assistantSend starts Claude Code on first use.
    std::function<std::string()>          assistantUnavailable;
    std::function<void(const std::string&)> assistantSend;
    std::function<void()>                 assistantStop;
    std::function<void()>                 assistantNewChat;
    std::function<void()>                 assistantEnableMcp;
    // Starts `claude auth login` (opens the browser) and waits for the sign-in.
    std::function<void()>                 assistantLogin;
    // `claude auth logout`: signs Claude Code out on this computer (all uses).
    std::function<void()>                 assistantLogout;
    std::function<void(EntityID)> restartParticleEmitter;
    // Lebende Partikel eines Emitters in der Editor-Vorschau (Viewport-Leiste).
    std::function<uint32_t(EntityID)> particleCount;
    // Why the material of an emitter is not shown (file missing, shader error); empty = fine.
    std::function<std::string(const std::string&)> particleMaterialError;
    // Does the scene light particles with this material? Empty = not known (not loaded, broken).
    std::function<std::optional<bool>(const std::string&)> particleMaterialLit;
    // Numbers of a material's own shader an emitter can set, with the material's values.
    std::function<std::vector<ParticleMaterialValue>(const std::string&)> particleMaterialValues;
    std::function<void(EntityID)> restartAnimationParticles;
    std::function<uint32_t(EntityID)> animationParticleCount;
    // Main OS window without its own frame (project launcher): the UI draws the
    // title bar. Unset callbacks = the window keeps the OS frame.
    std::function<bool()> windowHasCustomFrame;
    std::function<bool()> windowIsMaximized;
    std::function<void()> minimizeWindow;
    std::function<void()> toggleMaximizeWindow;
    // Drag region of the custom title bar in main viewport pixels; zero size clears it.
    std::function<void(float x, float y, float width, float height)> setWindowCaptionArea;
    // Öffnet einen nativen OS-Datei-Dialog für krom-project.json.
    // Gibt den ausgewählten Pfad zurück, oder "" wenn abgebrochen / nicht verfügbar.
    std::function<std::string()> browseForProjectFile;
    // Öffnet einen nativen OS-Ordner-Dialog für den Projektordner.
    std::function<std::string()> browseForProjectFolder;
    // Editor-Einstellungen > Externe Tools: Datei-/Ordnerauswahl fuer Werkzeugpfade
    // ("" bei Abbruch). folder=false waehlt eine .exe.
    std::function<std::string(bool folder)> browseForToolPath;
    // Prueft Build- und Shader-Werkzeuge mit den (ggf. noch nicht uebernommenen)
    // Werten im Hintergrund. buildToolsCheckResult liefert true, solange die Pruefung
    // laeuft; danach den Bericht (eine Zeile je Werkzeug) und ob alles gefunden wurde.
    std::function<void(const EditorPreferences&)> startBuildToolsCheck;
    std::function<bool(std::string& report, bool& ok)> buildToolsCheckResult;
    // Vorgabe fuer Projektlisten und neue Projekte (<Engine>/projects).
    // Projekte koennen auch in anderen Verzeichnissen liegen.
    std::string projectsRootDirectory;
    std::string           lastFileMessage;
    std::string           currentProjectName;
    std::string           backendName; // shown in the title bar, e.g. "Vulkan"
    // Pfad zum engine-seitigen editor/-Ordner (Icons, Logo usw.)
    // z.B. "F:/working/krom codex/editor"
    std::string           engineEditorDir;
    std::string           currentProjectRoot;
    std::string           engineAssetRoot;

    // Script-Registry fuer Serialisierung/Deserialisierung; null = kein Script-System aktiv.
    engine::script::ScriptRegistry* scriptRegistry = nullptr;

    // ── Scene-Management ─────────────────────────────────────────────────────
    // Name der primär aktiven Szene (ohne .json-Suffix), z.B. "Level1".
    std::string              currentEditorSceneName;
    // Alle .json-Dateien in Assets/Scenes/ (ohne Suffix) — aktualisiert bei
    // Projekt-Load / Szenenwechsel.
    std::vector<std::string> availableEditorScenes;
    // Alle aktuell geladenen Szenen: Index 0 = primäre, weitere = additiv geladen.
    std::vector<std::string> loadedEditorScenes;
    // Wechselt zu einer anderen Szene. additive=false → nicht-persistente
    // Entities werden zuerst entfernt, neue Szene wird primäre.
    // additive=true → bestehende Entities bleiben, neue Szene wird zusätzlich geladen.
    std::function<bool(const std::string& sceneName, bool additive)> switchEditorScene;
    // True when the primary scene differs from its file (camera position aside).
    std::function<bool()>    isEditorSceneModified;
    // Set by the "don't save" answer: the next scene switch leaves without saving.
    bool                     discardSceneChangesOnce = false;
    // Erstellt eine neue leere Szene mit dem angegebenen Namen im Standard-Szenenordner.
    std::function<bool(const std::string& sceneName)>                newEditorScene;
    // Erstellt eine neue leere Szene in einem beliebigen Ordner (absoluter Pfad).
    std::function<bool(const std::string& sceneName, const std::string& targetDir)> newEditorSceneInDir;
    // Entlädt alle Entities einer additiv geladenen Szene (via EditorSceneTagComponent).
    std::function<bool(const std::string& sceneName)>                unloadEditorScene;
    // Benennt eine Szene um (Datei + alle internen Referenzen).
    std::function<bool(const std::string& oldName, const std::string& newName)> renameEditorScene;
    // Löscht eine Szene (Datei + alle internen Referenzen).
    // Die aktive primäre Szene kann nur gelöscht werden wenn es mindestens eine weitere gibt.
    std::function<bool(const std::string& sceneName)>              deleteEditorScene;
    // Löscht eine Szenen-Datei direkt über absoluten Pfad (auch außerhalb von Assets/Scenes/).
    std::function<bool(const std::string& absolutePath)>           deleteEditorSceneByPath;
    // ── Szenenreihenfolge ─────────────────────────────────────────────────────
    // Index 0 = Startszene = LoadScene(1) im Spiel.
    // Persistiert in krom-project.json als "sceneOrder":[...].
    std::vector<std::string> sceneOrder;
    // Setzt neue Reihenfolge und persistiert sie sofort.
    std::function<void(const std::vector<std::string>&)> setSceneOrder;
    // ── Build ─────────────────────────────────────────────────────────────────
    // Szenen die beim Build übersprungen werden (z.B. Test-Level, DevScenes).
    // Synchronisiert aus m_buildExcludedScenes des KromEditorApp.
    std::vector<std::string> buildExcludedScenes;
    // Setzt/entfernt eine Szene aus der Ausschlussliste und persistiert in krom-project.json.
    std::function<void(const std::string& sceneName, bool excluded)> toggleBuildExclude;
    // Exportiert alle nicht-ausgeschlossenen Szenen als .kscene — der eigentliche Build.
    std::function<bool()>                                            buildAllScenes;
    std::function<bool()>                                            exportProject;
    std::function<bool(bool preview)>                                exportWeb;
    // Session-local export settings. Bits 0..3 select sun shadows, SSR, GI and far cascade.
    bool webQuality = false;
    int webEffects = 3;
    // Projekt-Runtime bauen und im eigenen Fenster starten (wie im Export).
    std::function<bool()>                                            playGame;
    // Play im Editor (Toolbar Start/Pause/Stop); playActive/playPaused setzt der Editor.
    std::function<bool()>                                            startPlay;
    std::function<void()>                                            togglePlayPause;
    std::function<void()>                                            stopPlay;
    bool                                                             playActive = false;
    bool                                                             playPaused = false;
    // Runtime-Build fuer Play/Export laeuft im Hintergrund: Play/Export sind dann
    // gesperrt, runtimeBuildStatus wird als Hinweis angezeigt (z. B. "[120/360] ...").
    bool                                                             runtimeBuildActive = false;
    bool                                                             scriptBuildActive = false;
    std::function<void()>                                            cancelBuild;
    std::string                                                      runtimeBuildStatus;
    // Text in the progress bar until a "[n/m]" line arrives; empty: "configuring".
    std::string                                                      runtimeBuildIdleLabel;
    float                                                            runtimeBuildSuccessSeconds = 0.f;
    // Shown in the status bar at the bottom of the main window while active.
    EditorShaderCompileStatus                                        shaderCompileStatus;
    bool sceneLoadActive = false;
    std::string sceneLoadName;
    std::string sceneLoadPhase;
    float sceneLoadProgress = 0.f;
    bool sceneLoadIndeterminate = false;

    const RenderStats* renderStats = nullptr;
    GpuPassTimingReport gpuPassTimings{};   // filled by the app each frame
    bool gtaoAvailable = true;                // false when the host did not register the GTAO add-on
    bool contactShadowAvailable = true;       // false when the host did not register the contact shadow add-on
    // Surface cache GI test: available, buttons and the last results (set by the app).
    bool surfaceCacheAvailable = false;
    std::function<std::vector<std::string>()> gatherProviders;
    bool hizAvailable = false;
    bool drawIndirectAvailable = false;
    bool wireframeAvailable = false;
    // Occlusion culling counters (candidates, phase 1, phase 2, occluded), a few
    // frames old; valid only while culling is on.
    bool occlusionStatsValid = false;
    uint32_t occlusionStats[4] = {};
    // Meshlet culling: meshlets drawn, tested and culled, triangles tested
    // and drawn (all from one delayed opaque pass readback); valid
    // only while it is on.
    bool meshletStatsValid = false;
    uint32_t meshletStats[5] = {};
    bool surfaceCacheBenchRunning = false;
    std::function<void()> startSurfaceCacheBench;
    std::function<void()> checkSurfaceCache;
    std::function<void()> resetSurfaceCache;
    std::string surfaceCacheStatus;
    std::string surfaceCacheCheckResult;
    std::vector<std::string> surfaceCacheBenchResults;
    // Automatic exposure as last measured (Inspector display); null without renderer.
    const renderer::addons::forward::AutoExposureStatus* autoExposureStatus = nullptr;
    renderer::RenderFrameDataView frameData{};

    float renderViewX = 0.f;
    float renderViewY = 0.f;
    float renderViewWidth = 1280.f;
    float renderViewHeight = 720.f;
    bool hierarchyPanelVisible = true;
    bool inspectorPanelVisible = true;
    bool sceneSettingsPanelVisible = true;
    bool assetsPanelVisible = true;
    bool consolePanelVisible = true;
    bool viewportPanelVisible = true;
    bool gamePanelVisible = true;
    float hierarchyPanelWidth = 288.f;
    float inspectorPanelWidth = 448.f;
    float assetsPanelHeight = 228.f;

    // Bild der Szene im Viewport-Panel (Bildschirmkoordinaten), Stand letzter UI-Frame.
    bool sceneViewRectValid = false;
    // Viewport-Reiter in diesem UI-Frame sichtbar (nicht von einem anderen Reiter verdeckt).
    bool sceneViewVisible = false;
    float sceneViewX = 0.f;
    float sceneViewY = 0.f;
    float sceneViewWidth = 0.f;
    float sceneViewHeight = 0.f;
    bool sceneViewHovered = false;
    // Vom Viewport-Panel gewuenschte Zielgroesse (0 = Panel nicht sichtbar); die App
    // legt das Render-Target an und liefert die ImGui-Textur zurueck.
    uint32_t sceneViewRequestWidth = 0u;
    uint32_t sceneViewRequestHeight = 0u;
    void* sceneViewTexture = nullptr;
    // Game-Reiter: Bild der Spielkamera (Bildschirmkoordinaten, Stand letzter UI-Frame).
    // Sichtbar = die App rendert diesen Frame die Spielkamera statt der Editor-Kamera.
    bool gameViewVisible = false;
    float gameViewX = 0.f;
    float gameViewY = 0.f;
    float gameViewWidth = 0.f;
    float gameViewHeight = 0.f;
    // Eingaben gehen an das Spiel (Game-Reiter fokussiert, waehrend Play).
    bool gameViewFocused = false;
    uint32_t gameViewRequestWidth = 0u;
    uint32_t gameViewRequestHeight = 0u;
    void* gameViewTexture = nullptr;
    // UI window (EditorUiWindow.hpp): fonts and canvas size of the project, and the
    // picture of its canvas. The app draws UiWindowFrame() into a target of the
    // requested size (0 = window closed).
    engine::addons::ui::UiSystem* gameUi = nullptr;
    uint32_t uiWindowRequestWidth = 0u;
    uint32_t uiWindowRequestHeight = 0u;
    void* uiWindowTexture = nullptr;
    // The window wants the picture of the game behind the layout; the app then draws the
    // game camera even if its tab is hidden, and gives the texture (invalid = none).
    bool uiWindowWantsGame = false;
    TextureHandle uiWindowGameTexture = TextureHandle::Invalid();
    float uiWindowGameAspect = 1.f;
    // Einmalig den Game-Reiter nach vorn holen (z. B. bei Play); oeffnet ein
    // geschlossenes Panel wieder.
    bool focusGamePanel = false;
    bool focusScenePanel = true;
    bool focusSceneSettingsPanel = false;
    bool dockSceneSettingsWithInspector = false;
    bool resetDockLayout = false;

    EditorFrameContext(ecs::World& w, MaterialSystem& m, assets::AssetRegistry& r, EditorState& s);
    ~EditorFrameContext();
    EditorFrameContext(const EditorFrameContext&) = delete;
    EditorFrameContext& operator=(const EditorFrameContext&) = delete;
};

struct EditorBackendCallbacks
{
    std::function<bool()>                init;
    std::function<void()>                shutdown;
    std::function<void()>                newFrame;
    std::function<EditorFrameContext*()> getFrameContext;
    std::function<void(EditorFrameContext&)> drawUI;
    std::function<void(ICommandList&)>   renderDrawData;
    std::function<RenderTargetHandle()>  getBackbufferRT;
};

std::unique_ptr<IEngineFeature> CreateEditorFeature(EditorBackendCallbacks callbacks);

// The viewport's 2D view (toolbar "2D"): orthographic from the front, pan and zoom.
// Leaving it brings back the 3D camera of before. Only the editor view changes.
inline constexpr float kViewport2DLensDeg = 1.f;   // long lens, nearly orthographic
void SetViewport2D(EditorState& state, bool enable, const math::Vec3* focus = nullptr);
// World units per screen pixel of the 2D view for a viewport this many pixels high.
[[nodiscard]] float Viewport2DUnitsPerPixel(const EditorState& state, float viewportHeight) noexcept;

[[nodiscard]] bool BuildEditorCameraRenderView(
    const EditorState& state,
    uint32_t           viewportWidth,
    uint32_t           viewportHeight,
    renderer::RenderView& outView,
    math::Vec3         ambientColor     = {0.03f, 0.03f, 0.03f},
    float              ambientIntensity = 1.f) noexcept;

} // namespace engine::renderer::addons::editor
