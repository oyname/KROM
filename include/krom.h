#pragma once

#include <cstdint>

#include "core/Math.hpp"
#include "core/RenderQuality.hpp"
#include "core/Types.hpp"
#include "platform/IInput.hpp"
#include "platform/IWindow.hpp"
#include "renderer/Environment.hpp"
#include "addons/forward/ForwardTonemap.hpp"
#include "addons/forward/ForwardAntiAliasing.hpp"
#include "addons/forward/ForwardShading.hpp"
#include "renderer/RendererTypes.hpp"

#include "ecs/ComponentMeta.hpp"
#include "ecs/Components.hpp"
#include "ecs/World.hpp"
#include "jobs/JobSystem.hpp"
#include "renderer/RenderLayers.hpp"
#include "addons/script/ScriptList.hpp"

#include <array>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

using LPENTITY = engine::EntityID;
using LPMATERIAL = engine::MaterialHandle;
using LPTEXTURE = engine::TextureHandle;
using LPMESH = engine::MeshHandle;

struct KromSurfaceHandle
{
    uint32_t id = 0u;
    [[nodiscard]] bool IsValid() const noexcept { return id != 0u; }
    bool operator==(const KromSurfaceHandle&) const noexcept = default;
    bool operator!=(const KromSurfaceHandle&) const noexcept = default;
};
using LPSURFACE = KromSurfaceHandle;

inline constexpr LPENTITY NULL_LPENTITY = engine::NULL_ENTITY;
inline const LPMATERIAL NULL_MATERIAL = engine::MaterialHandle::Invalid();
inline const LPTEXTURE NULL_TEXTURE = engine::TextureHandle::Invalid();
inline const LPMESH NULL_MESH = engine::MeshHandle::Invalid();
inline const LPSURFACE NULL_SURFACE{};

// Scene-Handle: identifiziert eine geladene Scene (inkl. async-geladene)
struct KromSceneHandle
{
    uint32_t id = 0u;
    [[nodiscard]] bool IsValid() const noexcept { return id != 0u; }
    bool operator==(const KromSceneHandle&) const noexcept = default;
    bool operator!=(const KromSceneHandle&) const noexcept = default;
};
using LPSCENE = KromSceneHandle;
inline const LPSCENE NULL_SCENE{};

namespace Krom {

using Vec2 = engine::math::Vec2;
using Vec3 = engine::math::Vec3;
using Vec4 = engine::math::Vec4;
using Quat = engine::math::Quat;

namespace MaterialModel {
constexpr int Lit = 0;
constexpr int Unlit = 1;
constexpr int PBR = 2;
} // namespace MaterialModel

struct ColorInput
{
    const char* texture = nullptr;
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};

    operator const char*() const noexcept { return texture; }
};

inline ColorInput Color(float r, float g, float b, float a = 1.0f)
{
    return ColorInput{nullptr, {r, g, b, a}};
}

inline ColorInput Texture(const char* path)
{
    return ColorInput{path, {1.0f, 1.0f, 1.0f, 1.0f}};
}

struct PBR
{
    ColorInput color = Color(1.0f, 1.0f, 1.0f, 1.0f);
    const char* normal = nullptr;
    float normalStrength = 1.0f;
    const char* orm = nullptr;
    float roughness = 0.8f;
    float metallic = 0.0f;
    float occlusion = 1.0f;
    Vec2 uvScale{1.0f, 1.0f};
    Vec2 uvOffset{0.0f, 0.0f};
};

struct MeshVertex
{
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 normal{0.0f, 0.0f, 0.0f};
    Vec2 uv{0.0f, 0.0f};
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
};

struct MeshData
{
    const char* name = "ProceduralMesh";
    const MeshVertex* vertices = nullptr;
    uint32_t vertexCount = 0u;
    const uint32_t* indices = nullptr;
    uint32_t indexCount = 0u;
    // true: vertices with a zero normal get a normal computed from their
    // triangles, the other normals are normalised. false: the normals are used
    // exactly as given (also later, when materials are assigned).
    bool generateNormals = true;
    bool generateTangents = true;
};

namespace Renderer {
constexpr int DX11 = 0;
constexpr int DX12 = 2;
constexpr int Vulkan = 3;
constexpr int WebGPU = 4;
} // namespace Renderer

[[nodiscard]] int DefaultRenderer() noexcept;
[[nodiscard]] const char* RendererName(int backend) noexcept;
[[nodiscard]] bool IsRendererAvailable(int backend);

struct AdapterInfo
{
    uint32_t    index         = 0u;
    std::string name;
    size_t      dedicatedVRAM = 0u;   // Bytes; 0 = unbekannt
    bool        isDiscrete    = true; // false = integrierte GPU
    int         featureLevel  = 0;   // DX: 100/110/120 usw.; GL: major*10+minor
};

// Listet alle verfuegbaren GPU-Adapter fuer ein Backend auf.
// Kann vor Graphics() aufgerufen werden.
[[nodiscard]] std::vector<AdapterInfo> EnumerateAdapters(int backend);

struct GraphicsConfig
{
    int backend = Renderer::Vulkan;
    uint32_t width = 1280u;
    uint32_t height = 720u;
    std::string title = "KROM";
    bool enableDebugLayer = false;
    bool enableForwardPlus = true;
    bool enableGtao = true;
    // Screen-space contact shadows of the main directional light.
    bool enableContactShadows = true;
    // Dynamic diffuse GI (surface cache + radiance cascades add-ons). Registered
    // here, switched by the project setting giEnabled and the quality level.
    bool enableGlobalIllumination = true;
    uint32_t maxShadowLights = 16u;
    uint32_t maxShadowViews = 64u;
    bool resizable = true;
    // false: Fenster wird erzeugt, aber nie angezeigt (z. B. Shader-Warm-up beim Export).
    bool visible = true;
    // false: Audio laeuft ohne Ausgabegeraet (Sounds werden verwaltet, aber nicht hoerbar).
    bool audioDevice = true;
    // VSync: shown at the next refresh. SmoothVSync: VSync with frame pacing,
    // every frame stays the same number of refreshes on screen (even frame times).
    // Unlimited: no wait for the display, as many frames as CPU and GPU allow.
    engine::platform::PresentMode presentMode = engine::platform::PresentMode::Unlimited;
    engine::platform::WindowMode windowMode = engine::platform::WindowMode::Windowed;
    std::array<float, 4> clearColor = {0.05f, 0.05f, 0.05f, 1.0f};
    engine::math::Vec3 ambientColor{0.02f, 0.02f, 0.03f};
    float ambientIntensity = 1.0f;
    // Resolve the primary monitor's current resolution at startup; width/height are the fallback.
    bool useSystemResolution = false;
};

using InitFn = std::function<bool()>;
using TickFn = std::function<void(float)>;

using Key = engine::platform::Key;
using MouseButton = engine::platform::MouseButton;

void SetAssetRoot(const std::filesystem::path& path);
const std::filesystem::path& GetAssetRoot();

// Überschreibt den Shader-Cache-Pfad. Optional — SetAssetRoot() setzt ihn
// automatisch neben das Asset-Verzeichnis, sodass Editor und Wrapper
// denselben Cache teilen.
void SetShaderCacheDir(const std::filesystem::path& path);

void SetConfig(const GraphicsConfig& config);
bool Graphics(const GraphicsConfig& config);
bool Graphics(int backend,
              int width,
              int height,
              const char* title = "KROM",
              float clearR = 0.05f,
              float clearG = 0.05f,
              float clearB = 0.05f,
              bool resizable = true);
bool Graphics(int width,
              int height,
              const char* title = "KROM",
              float clearR = 0.05f,
              float clearG = 0.05f,
              float clearB = 0.05f,
              bool resizable = true);

void OnInit(InitFn fn);
void OnUpdate(TickFn fn);

bool KeyDown(Key key);
bool KeyHit(Key key);
bool MouseButtonDown(MouseButton button);
bool MouseButtonHit(MouseButton button);        // pressed this frame
bool MouseButtonReleased(MouseButton button);   // let go this frame
// Mouse position in window pixels (0,0 = top left of the window's picture).
int MouseX();
int MouseY();
int MouseDeltaX();
int MouseDeltaY();
float MouseScrollDelta();

void Quit();
bool AppRunning();

LPENTITY CreateEntity(const char* name = nullptr);
bool IsAlive(LPENTITY entity);
bool DestroyEntity(LPENTITY entity);
bool SetName(LPENTITY entity, const char* name);
const char* GetName(LPENTITY entity);
LPENTITY FindChild(LPENTITY rootEntity, const char* name);
int CountChildren(LPENTITY entity);
LPENTITY GetChild(LPENTITY entity, int index);
// Nur Rendering an/aus — Entity laeuft weiter durch Systeme und Transform.
bool SetVisible(LPENTITY entity, bool visible, bool recursive = true);

// Vollstaendige Deaktivierung — entspricht Unity's gameObject.SetActive().
// Entity wird aus Rendering UND Systemen entfernt.
bool SetActive(LPENTITY entity, bool active, bool recursive = true);
bool SetParent(LPENTITY child, LPENTITY parent, bool keepWorldTransform = true);
bool Detach(LPENTITY child, bool keepWorldTransform = true);
bool SetPosition(LPENTITY entity, const engine::math::Vec3& position);
bool SetPosition(LPENTITY entity, float x, float y, float z);
bool SetRotationEulerDeg(LPENTITY entity, float pitch, float yaw, float roll);
// Returns (pitch, yaw, roll) in degrees of the current world rotation (parent
// chain included), also right after SetRotationEulerDeg/TurnEntity in the same step.
// Same convention as SetRotationEulerDeg and the editor inspector:
// q = yaw(Y) * pitch(X) * roll(Z), i.e. roll is applied first, then pitch, then yaw.
// Ranges: pitch [-90, 90], yaw and roll (-180, 180]; near |pitch| = 90 (gimbal lock)
// roll is returned as 0 and yaw carries the combined angle.
engine::math::Vec3 GetRotationEulerDeg(LPENTITY entity);
bool SetScale(LPENTITY entity, const engine::math::Vec3& scale);
bool SetScale(LPENTITY entity, float x, float y, float z);
bool SetScale(LPENTITY entity, float uniformScale);
bool MoveEntity(LPENTITY entity, float x, float y, float z);
bool TurnEntity(LPENTITY entity, float pitch, float yaw, float roll);
bool GetWorldBounds(LPENTITY entity,
                    engine::math::Vec3& outCenter,
                    engine::math::Vec3& outExtents,
                    float& outBoundingSphere);
// Turns the entity so that its world -Z points at target (world space, current
// positions, parent rotation accounted for); up is a world direction.
bool LookAt(LPENTITY entity, const engine::math::Vec3& target, const engine::math::Vec3& up = engine::math::Vec3::Up());
bool LookAt(LPENTITY entity, LPENTITY targetEntity, const engine::math::Vec3& up = engine::math::Vec3::Up());

LPENTITY CreateCamera(const char* name = "MainCamera",
                      const engine::math::Vec3& position = {0.0f, 2.0f, 10.0f},
                      float fovYDeg = 60.0f,
                      bool isMainCamera = true);

LPENTITY CreateDirectionalLight(const char* name = "Sun",
                                const engine::math::Vec3& position = {5.0f, 8.0f, 5.0f},
                                const engine::math::Vec3& eulerDeg = {-50.0f, -30.0f, 0.0f},
                                const engine::math::Vec3& color = {1.0f, 0.98f, 0.95f},
                                float intensity = 3.0f);
LPENTITY CreatePointLight(const char* name = "PointLight",
                          const engine::math::Vec3& position = {0.0f, 2.0f, 0.0f},
                          const engine::math::Vec3& color = {1.0f, 1.0f, 1.0f},
                          float intensity = 4.0f,
                          float range = 10.0f);
LPENTITY CreateSpotLight(const char* name = "SpotLight",
                         const engine::math::Vec3& position = {0.0f, 3.0f, 0.0f},
                         const engine::math::Vec3& eulerDeg = {-60.0f, 0.0f, 0.0f},
                         const engine::math::Vec3& color = {1.0f, 1.0f, 1.0f},
                         float intensity = 6.0f,
                         float range = 15.0f,
                         float innerDeg = 15.0f,
                         float outerDeg = 30.0f);
LPENTITY CreateAreaLight(const char* name = "AreaLight",
                         const engine::math::Vec3& position = {0.0f, 3.0f, 0.0f},
                         const engine::math::Vec3& eulerDeg = {-60.0f, 0.0f, 0.0f},
                         const engine::math::Vec3& color = {1.0f, 1.0f, 1.0f},
                         float intensity = 10.0f,
                         float range = 12.0f,
                         float width = 1.0f,
                         float height = 1.0f);
// Returns null and logs an error when the file is missing or its importer
// fails. A file whose extension has no importer is loaded as one simple mesh.
LPENTITY CreateEntityFromAsset(const char* path, const char* name = nullptr);
bool PrintAssetTree(const char* path);

// Returns null and logs an error when the file is missing or cannot be loaded.
LPMESH LoadMesh(const char* path);
LPTEXTURE LoadTexture(const char* path);
LPMATERIAL CreateTextureMaterial(const char* albedoTexturePath,
                                 int materialModel = MaterialModel::Lit,
                                 engine::math::Vec4 baseColorFactor = {1.0f, 1.0f, 1.0f, 1.0f},
                                 float roughness = 0.8f,
                                 float metallic = 0.0f);
LPMATERIAL CreateTextureMaterial(LPTEXTURE texture,
                                 int materialModel = MaterialModel::Lit,
                                 engine::math::Vec4 baseColorFactor = {1.0f, 1.0f, 1.0f, 1.0f},
                                 float roughness = 0.8f,
                                 float metallic = 0.0f);

// Lädt ein Material aus einer .mat-Datei (Editor-Workflow).
// Für rein programmatische Nutzung: CreateLitMaterial() verwenden.
// Returns null and logs an error when the file is missing or cannot be loaded.
LPMATERIAL LoadMaterial(const char* path);

// Erstellt ein Lit-Material direkt aus Code — kein .mat-File nötig.
// albedoTexturePath kann nullptr sein (dann reine Farbe via baseColorFactor).
// Der Handle kann direkt an SetMaterial() / SetMaterialRecursive() übergeben werden.
LPMATERIAL CreateLitMaterial(const char* albedoTexturePath = nullptr,
                              engine::math::Vec4 baseColorFactor = {1.0f, 1.0f, 1.0f, 1.0f},
                              float roughness = 0.8f,
                              float metallic = 0.0f);

bool SetMesh(LPENTITY entity, LPMESH mesh);
bool SetMaterial(LPENTITY entity, LPMATERIAL material);
bool SetMaterialRecursive(LPENTITY rootEntity, LPMATERIAL material);
bool SetTexture(LPENTITY entity,
                const char* albedoTexturePath,
                int materialModel = MaterialModel::Lit,
                bool recursive = true);
bool SetTexture(LPENTITY entity,
                LPTEXTURE texture,
                int materialModel = MaterialModel::Lit,
                bool recursive = true);
bool SetPBR(LPENTITY entity, const PBR& material, bool recursive = true);
// Both return false, log an error and leave the entity unchanged when the file
// is missing or cannot be loaded.
bool SetMeshFromAsset(LPENTITY entity, const char* path);
bool SetMaterialFromAsset(LPENTITY entity, const char* path);
LPMESH CreateMeshAsset(const MeshData& mesh);
LPENTITY CreateMeshEntity(const MeshData& mesh);
LPENTITY CreateMesh(const char* name = "Mesh");

LPSURFACE CreateSurface(LPENTITY meshEntity);
int AddVertex(LPSURFACE surface, float x, float y, float z, float u = 0.0f, float v = 0.0f);
int AddVertex(LPSURFACE surface, float x, float y, float z, float u, float v, float nx, float ny, float nz);
bool AddTriangle(LPSURFACE surface, int v0, int v1, int v2);
bool VertexNormal(LPSURFACE surface, int index, float nx, float ny, float nz);
bool VertexTexCoords(LPSURFACE surface, int index, float u, float v);
int CountVertices(LPSURFACE surface);
int CountTriangles(LPSURFACE surface);

engine::renderer::EnvironmentHandle CreateEnvironmentFromHDR(const char* path,
                                                             float intensity = 1.0f,
                                                             bool enableIBL = true);
void SetActiveEnvironment(engine::renderer::EnvironmentHandle environment);

// Render options. LoadProject sets them from the project settings (tab
// "Rendering" in the editor); the functions below change them at runtime, and
// scripts reach the same values through IScriptContext::GetRenderSettings().
// A change stays until the next change, also across scene loads. Only the
// exposure belongs to the scene: every scene load sets it again.
// Project files without a "rendering" block (written before the options moved
// there): each scene load sets all of them from the scene file, as before.

// Tonemap operator and exposure (EV stops, HDR colour *= 2^EV) of the forward
// pipeline.
void SetTonemapping(engine::renderer::addons::forward::TonemapOperator op, float exposureEv = 0.0f);
[[nodiscard]] engine::renderer::addons::forward::TonemapSettings GetTonemapping();
// Colour grading of the tonemap pass (white balance, filter, hue, contrast,
// saturation, lift/gamma/gain, AgX look). Belongs to the scene like the
// exposure: every scene load sets it again. Default = neutral.
void SetColorGrading(const engine::renderer::addons::forward::ColorGradingSettings& grading);
[[nodiscard]] engine::renderer::addons::forward::ColorGradingSettings GetColorGrading();

// MSAA for the scene: 1 = off, 2 or 4 samples (rounded down to these). Takes
// effect on the next frame.
void SetMsaa(uint32_t sampleCount);
[[nodiscard]] uint32_t GetMsaa();

// Screen-space AO (GTAO add-on), switchable at runtime; the project setting
// gtaoEnabled gives the start value. Off also drops the depth prepass. No effect
// without GTAO (enableGtao off); GetGtaoEnabled then returns false.
void SetGtaoEnabled(bool enabled);
[[nodiscard]] bool GetGtaoEnabled();
// Screen-space reflections (SSR add-on), switchable at runtime; the project
// setting ssrEnabled gives the start value. Off = probe/IBL reflections only.
void SetSsrEnabled(bool enabled);
[[nodiscard]] bool GetSsrEnabled();

// Screen-space contact shadows of the main directional light, switchable at
// runtime; the project setting contactShadowsEnabled gives the start value.
void SetContactShadowsEnabled(bool enabled);
[[nodiscard]] bool GetContactShadowsEnabled();
// Dynamic diffuse GI (surface cache + radiance cascades), switchable at runtime;
// the project setting giEnabled gives the start value (its other gi* values set
// how it looks), the quality level High switches it on. Switched on, the light
// builds up again over a few frames. No effect without the add-ons
// (enableGlobalIllumination off or no compute shaders); Get then returns false.
void SetGlobalIlluminationEnabled(bool enabled);
[[nodiscard]] bool GetGlobalIlluminationEnabled();
// Shadow-map quality for all lights (as in Unreal/Unity, not per light): tile
// edge in texels of each sun cascade and of each point/spot view (256..4096,
// rounded down to a power of two) and the filter (0 none, 1 PCF 3x3, 2 PCF 5x5,
// 3 Poisson, 4 PCSS, 5 PCF 7x7). The project settings shadowSunResolution,
// shadowLocalResolution and shadowFilter give the start values; the quality
// levels set them too.
void SetShadowQuality(uint32_t sunResolution, uint32_t localResolution, uint8_t filter);
void GetShadowQuality(uint32_t& sunResolution, uint32_t& localResolution, uint8_t& filter);
// Post-process anti-aliasing (off, FXAA, SMAA after tonemapping; TAA over
// several frames before bloom), in addition to MSAA; the project setting postAA gives the start value.
void SetPostAA(engine::RenderPostAA mode);
[[nodiscard]] engine::RenderPostAA GetPostAA();

// Quality level for a player's options menu: sets MSAA, post-AA, GTAO, SSR,
// contact shadows and shadow quality of Low / Medium / High at once (engine::RenderQualityPreset);
// Custom changes nothing. The level is remembered on this computer
// (user-settings.json below %LOCALAPPDATA%\KROM\Games\<window title>) and
// replaces the project's options at the next start. Runs started from the
// editor neither read nor write it. GetQualityLevel returns the level the
// current options match, or Custom.
void SetQualityLevel(engine::RenderQualityLevel level);
[[nodiscard]] engine::RenderQualityLevel GetQualityLevel();

// BRDF options of the PBR shaders (height-correlated visibility, diffuse Fresnel
// per light, multi-scatter compensation). All off = the former shading.
void SetShading(const engine::renderer::addons::forward::ShadingSettings& settings);
[[nodiscard]] engine::renderer::addons::forward::ShadingSettings GetShading();

// Post-process volumes (PostProcessVolumeComponent, made in the editor): weight
// 0..1 of the volume on entity, e.g. for a damage effect. Set returns false when
// the entity has no volume; Get then returns 0.
bool SetPostProcessWeight(LPENTITY entity, float weight);
[[nodiscard]] float GetPostProcessWeight(LPENTITY entity);

// Local reflection probes (add-on krom-probes). BakeReflectionProbe renders the
// scene from the entity's position into a cube, convolves it and saves it below
// the asset root as Baked/<sceneName>/<probe id>.kprobe; inside the probe's box
// it then replaces the global IBL. Adds a ReflectionProbeComponent if missing.
// Blocks for one frame plus the convolution (about a second). Needs a main camera.
bool BakeReflectionProbe(LPENTITY entity, const char* sceneName = "Scene");
// Global switch; off = global IBL everywhere.
void SetReflectionProbesEnabled(bool enabled);
// Specular occlusion: the specular IBL is darkened from AO, roughness and view
// angle instead of the plain AO factor. Programs without a project start with
// it off.
void SetSpecularOcclusion(bool enabled);
[[nodiscard]] bool GetSpecularOcclusion();
// Diagnostics: 0 off, 1 probe used per pixel, 2 blend weight, 3 specular occlusion.
void SetProbeDebugView(uint32_t view);

// -------------------------------------------------------------------------
// Scene-Management
// -------------------------------------------------------------------------

// Lädt eine .kscene synchron. Alle nicht-persistenten Entities werden vorher
// entfernt (exklusiver Wechsel). Gibt einen Scene-Handle zurück.
bool LoadProject(const char* projectFilePath);
void ApplyProjectGraphicsSettings(GraphicsConfig& config);
void SetEditorLiveStateEnabled(bool enabled);
bool EditorLiveStateEnabled();

LPSCENE LoadScene(const char* path);
LPSCENE LoadScene(int sceneIndex);
// Anzahl der Szenen aus der Projekt-Reihenfolge (gueltige Indizes: 1..Count).
int GetSceneCount();

// Lädt eine .kscene additiv — bestehende Entities bleiben erhalten.
LPSCENE LoadSceneAdditive(const char* path);
LPSCENE LoadSceneAdditive(int sceneIndex);

// Startet das Laden einer .kscene im Hintergrund (I/O + JSON-Parsing).
// Die Scene-Entities werden erst mit ActivateScene() in die World eingefügt.
LPSCENE LoadSceneAsync(const char* path);

// Gibt true zurück wenn der async-Ladevorgang abgeschlossen ist.
bool IsSceneReady(LPSCENE scene);

// Überträgt eine async-geladene Scene in die World (nur Main-Thread).
// Bei synchron geladenen Scenes ein No-Op (gibt true zurück).
bool ActivateScene(LPSCENE scene);

// Entfernt alle Entities der Scene aus der World (außer persistente).
void UnloadScene(LPSCENE scene);

// Entfernt alle nicht-persistenten Entities und Scenes.
void UnloadAll();

// Markiert eine Entity als persistent — sie überlebt UnloadScene / LoadScene.
void SetPersistent(LPENTITY entity);

// Markiert alle Entities einer Scene als persistent.
void SetScenePersistent(LPSCENE scene);

// Sucht eine Entity anhand ihres Namens (erste Übereinstimmung in der World).
LPENTITY FindEntity(const char* name);

// Gibt die aktive Main-Camera zurueck; Fallback ist die erste CameraComponent.
LPENTITY GetMainCamera();

// -------------------------------------------------------------------------
// Layer & Tag API
// -------------------------------------------------------------------------

// Layer-Konstanten direkt im Krom-Namespace verfuegbar machen.
namespace Layer {
    inline constexpr uint32_t Default     = engine::renderer::LAYER_DEFAULT;
    inline constexpr uint32_t EditorGizmo = engine::renderer::LAYER_EDITOR_GIZMO;
    inline constexpr uint32_t Transparent = engine::renderer::LAYER_TRANSPARENT;
    inline constexpr uint32_t UI          = engine::renderer::LAYER_UI;
    inline constexpr uint32_t User0       = engine::renderer::LAYER_USER_0;
    inline constexpr uint32_t User1       = engine::renderer::LAYER_USER_1;
    inline constexpr uint32_t User2       = engine::renderer::LAYER_USER_2;
    inline constexpr uint32_t User3       = engine::renderer::LAYER_USER_3;
    inline constexpr uint32_t All         = engine::renderer::LAYER_ALL;
    inline constexpr uint32_t None        = engine::renderer::LAYER_NONE;
} // namespace Layer

// Setzt die layerMask der MeshComponent einer Entity (Bit 0..31, siehe Layer::*).
bool        SetLayer(LPENTITY entity, uint32_t layerMask);

// Sets the layerMask of every MeshComponent in the hierarchy below rootEntity
// (rootEntity included). Returns true when at least one mesh was changed.
bool        SetLayerRecursive(LPENTITY rootEntity, uint32_t layerMask);

// Gibt die layerMask der MeshComponent zurueck (oder LAYER_DEFAULT wenn keine Mesh vorhanden).
uint32_t    GetLayer(LPENTITY entity);

// Setzt die cullingMask der CameraComponent (welche Layer die Kamera sieht).
bool        SetCameraLayers(LPENTITY camera, uint32_t cullingMask);

// Gibt die cullingMask der CameraComponent zurueck (oder LAYER_ALL wenn keine Kamera).
uint32_t    GetCameraLayers(LPENTITY camera);

// Setzt oder aktualisiert das Tag einer Entity (erstellt TagComponent falls noetig).
bool        SetTag(LPENTITY entity, const char* tag);

// Gibt den Tag-String der Entity zurueck, oder "" wenn kein Tag vorhanden.
const char* GetTag(LPENTITY entity);

// Sucht die erste Entity mit dem gegebenen Tag (linear, erste Uebereinstimmung).
LPENTITY    FindEntityByTag(const char* tag);

// Sucht eine Entity nur innerhalb der angegebenen Scene.
LPENTITY FindEntityInScene(LPSCENE scene, const char* name);

// -------------------------------------------------------------------------

int Run();
int Run(TickFn fn);
void WarmUpShaders();
// Export warm-up: spawns every prefab (without scripts) and one cube per .mat
// below the asset root in front of the main camera, so that the next frames
// compile their shader variants under the current scene's lighting. The objects
// belong to the current scene and go with the next LoadScene. Returns how many
// objects were spawned.
int SpawnShaderWarmupAssets();
// Shader compiles missing from shader-bin run on the engine's worker pool
// (fxc/DXC on the workers, GPU upload on the render thread). While a compile is
// pending its materials are not drawn, so this is meant for the export warm-up,
// not for a running game. Needs Graphics(); off by default.
void SetParallelShaderCompiles(bool enabled);
// True while background shader compiles are queued or running.
[[nodiscard]] bool ShaderCompilesPending();
void Shutdown();

// =========================================================================
// Ebene 2 — Component-Zugriff
// =========================================================================

// Gibt die Component-Registry zurueck. Funktioniert auch vor Graphics3D(),
// sodass RegisterComponent<T>() schon im Programmkopf aufgerufen werden kann.
[[nodiscard]] engine::ecs::ComponentMetaRegistry& GetComponentRegistry();

// Gibt die ECS-World zurueck. Erfordert vorherigen Graphics3D()-Aufruf.
[[nodiscard]] engine::ecs::World& GetWorld();

// Worker pool of the engine for short compute jobs (ParallelFor, Dispatch,
// DispatchReturn). It runs between Graphics3D() and Shutdown(); outside of that
// every job runs on the calling thread. Shutdown() first waits for all queued
// jobs, then tears the engine down, then stops the pool.
[[nodiscard]] engine::jobs::JobSystem& GetJobSystem();

// Meldet einen eigenen Komponenten-Typ an. Muss vor dem ersten
// AddComponent<T>() / world.View<T>() fuer diesen Typ aufgerufen werden.
template<typename T>
inline void RegisterComponent(const char* name = nullptr)
{
    engine::ecs::RegisterComponent<T>(GetComponentRegistry(), name);
}

// Gibt einen Zeiger auf die Komponente T der Entity zurueck, oder nullptr.
template<typename T>
[[nodiscard]] inline T* GetComponent(LPENTITY e)
{
    return GetWorld().Get<T>(e);
}

// Fuegt der Entity eine Komponente T hinzu und gibt eine Referenz zurueck.
// Assertion wenn T bereits vorhanden.
template<typename T>
inline T& AddComponent(LPENTITY e, T component = T{})
{
    return GetWorld().Add<T>(e, std::move(component));
}

template<typename T>
[[nodiscard]] inline bool HasComponent(LPENTITY e)
{
    return GetWorld().Has<T>(e);
}

template<typename T>
inline void RemoveComponent(LPENTITY e)
{
    GetWorld().Remove<T>(e);
}

// =========================================================================
// Ebene 3 — Systeme
// =========================================================================

// Systeme laufen jeden Frame nach dem User-Tick-Callback, vor TransformSystem.
using SystemFn = std::function<void(engine::ecs::World&, float dt)>;
void RegisterSystem(SystemFn fn);

// Spielzeit: Tick, Systeme, Scripts, Physik und Animation laufen mit
// Frame-Delta * TimeScale. 0 = Pause, 0.5 = Zeitlupe; begrenzt auf [0, 100],
// wirkt ab dem naechsten Frame. Scripts: ctx.SetTimeScale().
void  SetTimeScale(float scale);
float GetTimeScale();

// Physik-Posen zwischen den letzten zwei festen Schritten interpolieren
// (Standard: an). Glaettet die Darstellung, wenn mehr Frames als
// Physikschritte (1/60 s) laufen; kostet bis zu einen Schritt Verzoegerung.
// Scripts: ctx.SetPhysicsInterpolation(). Diese freien Funktionen gibt es nur
// in der Runtime — Projekt-Scripts werden auch in den Editor kompiliert und
// duerfen deshalb nur die Script-API (ctx) benutzen.
void SetPhysicsInterpolation(bool enabled);
bool GetPhysicsInterpolation();

// =========================================================================
// Script-System (addon/script)
// =========================================================================
#ifndef KROM_SCRIPT
#define KROM_SCRIPT(Type)
#endif

// The editor reads scripts from their declarations: a class deriving directly
// from engine::script::ComponentScript is a script, and its public variables of
// type float, int, bool, engine::math::Vec3, std::string or engine::EntityID are
// fields (shown in the inspector, saved with the scene). One variable per line.
//   KROM_HIDE   float cached = 0.f;      // public, but not a field
//   KROM_PREFAB std::string effect;      // a prefab reference instead of text
// The older marker comments (// KROM_SCRIPT(Name), // KROM_FIELD(Name, field, Type))
// still work; a class that has them gets exactly the fields they list.
#ifndef KROM_HIDE
#define KROM_HIDE
#endif
#ifndef KROM_PREFAB
#define KROM_PREFAB
#endif

// Klassen-basiertes Script-System. Scripts werden in .kscene (SceneSerializer-
// Format) als "ScriptList"-Komponente des Entities serialisiert.
//
// Nutzung:
//   1. Script-Klasse von engine::script::ComponentScript ableiten.
//   2. Im Init-Code per GetScriptRegistry().Register<MyScript>("MyScript")
//      registrieren.
//   3. Per AddScript() zur Laufzeit hinzufügen oder im Editor zuweisen.

// Gibt die globale ScriptRegistry zurück (zum Registrieren von Klassen).
[[nodiscard]] engine::script::ScriptRegistry& GetScriptRegistry();

// Registriert eine Script-Klasse.
template<typename T>
inline void RegisterScriptClass(const char* name)
{
    GetScriptRegistry().Register<T>(name);
}

// Fügt einer Entity zur Laufzeit ein Script hinzu.
inline bool AddScript(LPENTITY entity, const char* className)
{
    if (!entity.IsValid()) return false;
    engine::ecs::World& world = GetWorld();
    auto* sl = world.Get<engine::script::ScriptList>(entity);
    if (!sl)
    {
        engine::script::ScriptList newList;
        newList.SetOwnerEntity(entity);
        world.Add<engine::script::ScriptList>(entity, std::move(newList));
        sl = world.Get<engine::script::ScriptList>(entity);
    }
    if (!sl) return false;
    return sl->Add(className, entity, GetScriptRegistry());
}

} // namespace Krom
