# KROM ENGINE API REFERENCE

This reference describes how to use the KROM ENGINE API.

The focus is on the direct engine path:
- engine initialization and the frame loop
- platform window and input
- backend selection (DX11 / Vulkan)
- render features / AddOns
- ECS usage
- mesh and material setup
- gameplay: scripts (§15), physics (§16), scenes and prefabs (§17), audio (§18)

For architecture and high-level usage flow, see the API Overview.

> **Conventions.** Code samples assume `using namespace engine;`. Fully qualified,
> the types live in `engine::platform` (window/input), `engine::renderer`
> (`PlatformRenderLoop`, `RenderSystem`, `MaterialSystem`, `RenderView`,
> `DeviceFactory`), `engine::ecs` (`World`, `ComponentMetaRegistry`), `engine`
> (core components, `Scene`), `engine::math` (`Vec3`, `Mat4`, ...), and the AddOns under
> `engine::addons::*` / `engine::renderer::addons::*`. AddOn component types and their
> `Register…Components` functions live directly in `engine`; only feature factories
> and AddOn helpers sit in the AddOn namespaces.
>
> All signatures below are taken from the current headers; listings are shortened to the
> members you normally use. Where a subsystem is only summarized (asset loading), that is
> called out explicitly rather than invented.

---

## 1. Window and Platform

KROM does not expose a single Win32 window class. Windowing goes through a
platform-neutral abstraction (`IPlatform` creates an `IWindow`); concrete platforms
are Win32 (`platform::win32::Win32Platform`), GLFW (`platform::GLFWPlatform`), and a
headless platform for tests (`NullPlatform`).

### `platform::WindowDesc`

Configures the window.

```cpp
struct WindowDesc
{
    uint32_t    width             = 1280u;
    uint32_t    height            = 720u;
    bool        visible           = true;
    bool        resizable         = true;
    bool        decorated         = true;   // false: no OS frame/title bar (app draws its own)
    WindowMode  windowMode        = WindowMode::Windowed;
    uint32_t    framebufferWidth  = 1280u;
    uint32_t    framebufferHeight = 720u;
    std::string title             = "KROM Engine";
    MonitorRect monitor{};                  // invalid (default): the platform decides
    PresentMode presentMode       = PresentMode::SmoothVSync;
};

enum class WindowMode { Windowed, Maximized, BorderlessWindowed, Fullscreen };

// How finished frames reach the screen.
enum class PresentMode : uint8_t
{
    VSync,        // shown at the next refresh after the frame is done
    SmoothVSync,  // VSync, every frame the same number of refreshes on screen (frame pacing)
    Unlimited,    // no wait for the display
};
```

### `platform::IWindow`

Platform-neutral window interface (shortened).

```cpp
class IWindow
{
public:
    virtual bool             Create(const WindowDesc& desc) = 0;
    virtual void             Destroy() = 0;
    virtual WindowEventState PumpEvents(IInput& input) = 0;

    virtual bool        IsOpen() const = 0;
    virtual bool        ShouldClose() const;        // default: !IsOpen()
    virtual void        RequestClose() = 0;
    virtual void        Resize(uint32_t width, uint32_t height) = 0;
    virtual void        SetTitle(const char* title);

    // Window state (defaults are no-ops on platforms without support):
    virtual void SetResizable(bool resizable);
    virtual void Maximize();
    virtual void Minimize();
    virtual void Restore();
    virtual bool IsWindowMaximized() const;
    virtual void SetDecorated(bool decorated);
    virtual bool IsDecorated() const;
    virtual void SetCaptionArea(int32_t x, int32_t y, int32_t width, int32_t height); // drag region for undecorated windows

    virtual NativeWindowHandle GetNativeWindowHandle() const = 0; // typed: Win32 HWND / GLFW window
    virtual uint32_t    GetWidth() const = 0;
    virtual uint32_t    GetHeight() const = 0;
    virtual uint32_t    GetFramebufferWidth() const;
    virtual uint32_t    GetFramebufferHeight() const;
    virtual float       GetDPIScale() const;
    virtual double      GetRefreshRateHz() const;   // 0 if unknown
    virtual const char* GetBackendName() const = 0;
    virtual std::vector<std::filesystem::path> ConsumeDroppedFiles();
};
```

> `PumpEvents(IInput&)` both processes OS messages and feeds key/mouse events into the
> supplied input object. It returns a `WindowEventState` (quit requested, resized, new
> size). In normal use you do **not** drive `IWindow` directly —
> `PlatformRenderLoop::Tick` pumps events for you.

### `platform::IPlatform`

Owns platform initialization, the window factory, input, threading, and timing.

```cpp
class IPlatform
{
public:
    virtual bool             Initialize() = 0;
    virtual void             Shutdown() = 0;
    virtual void             PumpEvents() = 0;
    virtual double           GetTimeSeconds() const = 0;
    virtual IWindow*         CreateWindow(const WindowDesc& desc) = 0;
    virtual IInput*          GetInput() = 0;
    virtual IThreadFactory*  GetThreadFactory() = 0;
    virtual void             GetPrimaryMonitorSize(uint32_t& w, uint32_t& h) const; // 0/0 if unknown
    virtual bool             GetStartupMonitor(MonitorRect& out) const;            // monitor under the cursor
};
```

You call `Initialize()` yourself, then pass the `IPlatform&` into
`PlatformRenderLoop::Initialize`; the loop creates the window through it.

---

## 2. Input

KROM input is **instance-based** (no global/static input state). You obtain the active
`IInput` from the platform, or via `loop.GetInput()`.

### `platform::Key` / `platform::MouseButton` / `platform::GamepadButton`

```cpp
enum class Key : uint16_t {
    Unknown, Escape, Space, Enter, Tab, Backspace,
    LeftShift, RightShift, LeftCtrl, RightCtrl, LeftAlt, RightAlt,
    Left, Right, Up, Down,
    Home, End, PageUp, PageDown, Insert, Delete,
    A, B, /* ... */ Z,
    Num0, /* ... */ Num9,
    Plus, Minus, Equals,
    F1, /* ... */ F12,
    Count
};

enum class MouseButton : uint8_t { Left, Right, Middle, X1, X2, Count };

enum class GamepadButton : uint8_t {
    None, South, East, West, North, LeftBumper, RightBumper, Back, Start,
    LeftStick, RightStick, DpadUp, DpadRight, DpadDown, DpadLeft, Count
};
```

### `platform::IInput`

```cpp
class IInput
{
public:
    virtual void BeginFrame() = 0;   // once per frame, before queries

    // Fed by the windowing layer:
    virtual void OnKeyEvent(const InputKeyEvent&) = 0;
    virtual void OnMouseButtonEvent(const InputMouseButtonEvent&) = 0;
    virtual void OnMouseMoveEvent(const InputMouseMoveEvent&) = 0;
    virtual void OnMouseScrollEvent(const InputMouseScrollEvent&) = 0;

    // Keyboard:
    virtual bool KeyDown(Key) const = 0;      // currently held
    virtual bool KeyHit(Key) const = 0;       // pressed this frame
    virtual bool KeyReleased(Key) const = 0;  // released this frame

    // Mouse:
    virtual bool    MouseButtonDown(MouseButton) const = 0;
    virtual bool    MouseButtonHit(MouseButton) const = 0;
    virtual bool    MouseButtonReleased(MouseButton) const = 0;
    virtual int32_t MouseX() const = 0;
    virtual int32_t MouseY() const = 0;
    virtual int32_t MouseDeltaX() const = 0;
    virtual int32_t MouseDeltaY() const = 0;
    virtual float   MouseScrollDelta() const = 0;
    virtual MousePosition GetMousePosition() const;
    virtual void    SetCursorMode(bool captured, bool hidden);

    // Event queue and gamepad (default: nothing):
    virtual bool PollEvent(InputEvent& outEvent);
    virtual bool GamepadDown(GamepadButton) const;
};
```

`IsKeyPressed` / `IsMouseButtonPressed` are aliases for `KeyDown` / `MouseButtonDown`.

### Example

```cpp
platform::IInput* input = loop.GetInput();

if (input->KeyDown(platform::Key::Left))   { /* continuous movement */ }
if (input->KeyHit(platform::Key::Space))   { /* one-shot action     */ }
```

> `BeginFrame()` is invoked by the platform layer each frame; you normally only query.

---

## 3. Backend Selection

Backends are registered as factories and selected by an enum at initialization time.

```cpp
// engine::renderer::DeviceFactory
enum class BackendType { Null, DirectX11, DirectX12, Vulkan };
```

- `Null` — headless/no-op device (tests, CI).
- `DirectX11`, `Vulkan` — the two shipped rendering backends (HLSL shaders for both).
- `DirectX12` — reserved in the enum; no backend is registered for it.

You pass the chosen `BackendType` into `PlatformRenderLoop::Initialize`. Device details
are described by `IDevice::DeviceDesc`:

```cpp
struct DeviceDesc
{
    bool        enableDebugLayer    = false;
    bool        enableGpuValidation = false;
    uint32_t    adapterIndex        = 0u;   // which adapter to use
    std::string appName;
};
```

Available adapters for a backend can be listed without creating a device via the
`DeviceFactory` registry (`EnumerateAdapters(backend)` → `std::vector<AdapterInfo>`);
the index then goes into `DeviceDesc::adapterIndex`.

---

## 4. Runtime Loop — `renderer::PlatformRenderLoop`

The outer runtime entry point. It owns the window, input, device, and `RenderSystem`,
and runs one frame at a time.

```cpp
class PlatformRenderLoop
{
public:
    bool Initialize(DeviceFactory::BackendType backend,
                    platform::IPlatform& platform,
                    const platform::WindowDesc& windowDesc,
                    events::EventBus* eventBus = nullptr,
                    const IDevice::DeviceDesc& deviceDesc = {});
    void Shutdown();

    bool Tick(const ecs::World& world,
              const MaterialSystem& materials,
              const RenderView& view,
              platform::IPlatformTiming& timing,
              const FramePipelineCallbacks& callbacks = {});

    // Overload with offscreen render requests (render-to-texture):
    bool Tick(const ecs::World& world,
              const MaterialSystem& materials,
              const RenderView& view,
              platform::IPlatformTiming& timing,
              const FramePipelineCallbacks& callbacks,
              std::span<const OffscreenRenderRequest> offscreenRequests);

    void SetPreRenderCallback(std::function<void(float dt)> cb); // animation/physics/AI

    bool               ShouldExit() const noexcept;
    platform::IWindow* GetWindow() const noexcept;
    platform::IInput*  GetInput()  const noexcept;
    RenderSystem&      GetRenderSystem() noexcept;
};
```

### Functions

- `Initialize(...)` — creates window + device + swapchain and brings the renderer up.
  The platform must already be initialized. Register your render features **before**
  calling this (see §5).
- `Tick(world, materials, view, timing)` — pumps events and renders one frame from the
  current ECS state. Returns `false` when the window has been closed (nothing is
  rendered in that call), when the frame could not be rendered, or when
  platform/window/input are missing. Use `ShouldExit()` to tell "window closed" apart
  from a failed frame.
- `SetPreRenderCallback(cb)` — runs once per frame after event pumping and before
  rendering; this is where game-side systems (animation, physics, AI) advance.
- `GetRenderSystem()` — access point for feature registration and stats.
- `Shutdown()` — clean teardown (safe at end of run). It does not shut down the platform.

---

## 5. Render Features / AddOns — `RenderSystem`

KROM is AddOn-based: the renderer only extracts and draws what registered **features**
describe. Register them on the loop's `RenderSystem` before `Initialize`.

```cpp
auto& rs = loop.GetRenderSystem();
rs.RegisterFeature(addons::mesh_renderer::CreateMeshRendererFeature());
rs.RegisterFeature(addons::lighting::CreateLightingFeature());
rs.RegisterFeature(renderer::addons::forward::CreateForwardFeature());   // or Forward+ via config
```

`RegisterFeature` returns `bool` (`false` for a null feature or after `Initialize`).

Forward+ and bloom are options of the forward feature:

```cpp
renderer::addons::forward::ForwardFeatureConfig cfg{};
cfg.mode        = renderer::addons::forward::ForwardRendererMode::ForwardPlus;
cfg.enableBloom = true;     // default false
rs.RegisterFeature(renderer::addons::forward::CreateForwardFeature(cfg));
```

`ForwardFeatureConfig` also carries the clear color, `enableEnvironmentBackground`,
the bloom parameters, and shared settings objects (`tonemapSettings`,
`autoExposureStatus`, `msaaSettings`, `postAASettings`, `shadingSettings`) that the
owner can change at runtime.

Verified feature factories and their namespaces:

| Factory | Namespace | Purpose |
| --- | --- | --- |
| `CreateMeshRendererFeature()` | `engine::addons::mesh_renderer` | mesh extraction/draw |
| `CreateLightingFeature()` | `engine::addons::lighting` | light extraction |
| `CreateForwardFeature(config = {})` | `engine::renderer::addons::forward` | forward render pipeline (Forward+ via config) |
| `CreateShadowFeature(config = {})` | `engine::addons::shadow` | cached shadow maps / CSM (`ShadowFeatureConfig`: `maxShadowLights`, `maxShadowViews`, `maxShadowAtlasResolution`, `quality`) |
| `CreateGtaoFeature(outResources = nullptr)` | `engine::renderer::addons::gtao` | GTAO ambient occlusion |
| `CreateContactShadowFeature(outResources = nullptr, sceneBvh = nullptr)` | `engine::renderer::addons::contact_shadow` | contact shadows for one directional light and up to five point or spot lights in screen space or via the shared scene BVH (`ContactShadowSettings::mode`) |
| `CreateSsrFeature(outResources = nullptr)` | `engine::renderer::addons::ssr` | screen-space reflections |
| `CreateProbeFeature(outRuntime = nullptr)` | `engine::addons::probes` | local reflection probes |
| `CreateSceneBvhFeature(resources)` | `engine::renderer::addons::scene_bvh` | shared BVH4 buffers and material indices for scene queries |
| `CreateSurfaceCacheFeature(outResources, scene = {})` | `engine::renderer::addons::surface_cache` | global illumination (surface cache) |
| `CreateOutlineFeature(getSelected, shouldOutlineEntity)` | `engine::renderer::addons::outline` | screen-space selection outline |
| `CreateEditorFeature(callbacks)` | `engine::renderer::addons::editor` | ImGui editor integration |

Register features before `Initialize`. For a shared BVH, create one
`std::shared_ptr<scene_bvh::SceneBvhResources>` per renderer and register
`CreateSceneBvhFeature(resources)` before its consumers. Pass the same pointer
to `CreateSurfaceCacheFeature` and `CreateContactShadowFeature`. Omitting that
argument gives the surface cache its own BVH for compatibility with standalone
hosts. Contact shadows then stay in screen space.

Each shadow-casting light can opt out with `shadowSettings.contactShadows = false`.
This leaves regular shadows enabled. The first eligible directional light has a
separate slot. Local lights share `ContactShadowSettings::localLimit` (0–5, default 5).
By default their contribution fades from 25 to 30 metres between camera and light
(`localFadeStart`, `localDistance`). The existing surface depth fade still applies
from 40 to 50 metres. The selector checks whether the light volume intersects the
view, then ranks candidates by `contactPriority` (0 automatic, 1 low, 2 medium,
3 high). Automatic and medium use the same rank. Within a rank, intensity, distance,
estimated coverage and previous selection determine the order. The contact debug
view shows the darkest selected mask at each pixel. Lit and PBR shading apply each
mask only to the corresponding direct light.

Each consumer calls `RegisterUser(user, predicate)` on the shared resources
during initialization and `UnregisterUser(user)` on shutdown. Use a distinct
`scene_bvh::User` per consumer. The predicate reads the current enable state.
With all users off, the next extraction releases the buffers. Main views share
one update per world and frame. Read `scene_bvh::SceneBvhFrameData` from the
snapshot and skip tracing if absent. `BindSceneBvh` binds buffer slots 0 through
3 and, for the alpha test, buffer slot 29 and texture slot 28 for
`shaders/scene_bvh_trace.hlsl`. Use `TraceShadow` for direct visibility
and `TraceShadowClosest` for the distance to a caster as the shadow maps see it
(single-sided casters on the face the ray leaves through). `TraceContactClosest`
takes both faces and gives the point where the ray enters a caster (contact
shadows; CPU: `collision::WideBvhTraceContactClosest`). General GI queries
still see non-casters. Skinned meshes are excluded.

Rays respect alpha-tested materials: `scene_bvh::AlphaMaterials` keeps the
opacity (base color alpha) of up to 64 textures at 512x512 and follows what the
shadow pass of the material tests (cutoff, opacity factor, UV transform, box
projection). Opaque to rays, with one warning in the log, are materials with a
shadow shader of their own, with a compressed or HDR texture, and those beyond
the 64 textures. A shader that asks for the geometry alone sets
`gBvhIgnoreAlpha` around the ray, or defines `KROM_SCENE_BVH_NO_ALPHA_TEST`
before the include, which also drops the two resources.

Skinned meshes are in the BVH with a copy of the BLAS per instance. The graph
pass `SceneBvhSkin` (first in the frame) moves its triangles and boxes into the
current pose on the GPU (`collision/SkinnedBvh.hpp`,
`shaders/scene_bvh_skin.hlsl`); nothing runs while no pose changes. Shadow and
contact queries see them, `TraceClosest`/`TraceAny` (GI) and the change list do
not (`kSceneBvhInstanceShadowOnly`).

`world->bvh.MissingCasters()` lists the world
boxes of shadow casters that are drawn but not in the BVH (asset not loaded,
BLAS still building, skinned without a pose or without compute); contact shadows in Hybrid mode run their depth
march only where the contact ray passes one of them
(`FillContactShadowMarchBoxes`, at most `kContactShadowMaxMarchBoxes` within
`kContactShadowMarchDistance` of the camera, otherwise everywhere).

After a frame, read back stats via `loop.GetRenderSystem().GetStats()`.

The remaining shipped AddOns are **not** render features. They contribute component
metas (`RegisterAnimationComponents`, `RegisterParticleComponents`,
`RegisterPrefabInstanceComponent`, `RegisterPhysicsComponents`,
`RegisterAudioComponents`, `RegisterProbeComponents`, `RegisterPostProcessComponents`,
…) and/or helper functions and services — e.g. the camera AddOn provides
`addons::camera::BuildPrimaryRenderView(...)` / `BuildRenderViewFromCamera(...)`
instead of a feature.

> Bloom and tonemapping are **not** separate user features — they are stages of the
> standard forward frame. Bloom requires **both** `ForwardFeatureConfig::enableBloom = true`
> (default `false`) and `RenderView::enableBloom` (default `true`) for that view.
> Tonemapping uses the default tonemap material (see §12). The per-view toggles only
> switch features that are registered: `RenderView::enableAmbientOcclusion` needs the
> GTAO feature, `enableShadows` the shadow feature, `enableScreenSpaceReflections` the
> SSR feature, and `enableSelectionOutline` the outline feature.

---

## 6. ECS Core

### `ecs::ComponentMetaRegistry`

Declares which component types exist and how they are reflected. The `World` is built
**from** a populated registry — there is no default `World`.

```cpp
ecs::ComponentMetaRegistry registry;
RegisterCoreComponents(registry);           // all in namespace engine
RegisterMeshRendererComponents(registry);
RegisterCameraComponents(registry);
RegisterLightingComponents(registry);
```

### `ecs::World`

```cpp
class World
{
public:
    explicit World(ComponentMetaRegistry& registry);   // no default ctor, not copyable

    EntityID CreateEntity();
    void     DestroyEntity(EntityID id);
    bool     IsAlive(EntityID id) const noexcept;
    size_t   EntityCount() const noexcept;

    template<typename T, typename... Args> T& Add(EntityID id, Args&&...);
    template<typename T> void    Remove(EntityID id);
    template<typename T> void    SetComponent(EntityID id, T component);
    template<typename T> T*      Get(EntityID id) noexcept;          // const overload too
    template<typename T> bool    Has(EntityID id) const noexcept;

    template<typename... Ts, typename Func> void View(Func&& func);   // iterate matches (const overload too)
    template<typename Func> void ForEachAlive(Func&& func) const;

    void SetEntityDestroyedCallback(std::function<void(EntityID)> callback);
};
```

> Note the names vs. other engines: the ECS container is `ecs::World` (not a
> "Registry"), and iteration is `world.View<A, B>(fn)`.

### Example

```cpp
ecs::World world(registry);

EntityID e = world.CreateEntity();
world.Add<TransformComponent>(e);
world.Add<WorldTransformComponent>(e);
world.Add<NameComponent>(e, NameComponent{"Cube"});

world.View<TransformComponent, MeshComponent>(
    [](EntityID id, TransformComponent& t, MeshComponent& m) { /* ... */ });
```

### Handle Types

Resources are referenced by typed, generation-checked handles (`MeshHandle`,
`MaterialHandle`, `ShaderHandle`, `TextureHandle`, `BufferHandle`,
`EnvironmentHandle`, …). Construct test/explicit handles with `Handle::Make(index, gen)`
and check with `IsValid()`.

---

## 7. Core Components (`engine`, via `RegisterCoreComponents`)

### `TransformComponent`

```cpp
struct TransformComponent
{
    Vec3 localPosition{0,0,0};
    Quat localRotation = Quat::Identity();
    Vec3 localScale{1,1,1};
    bool inheritParentScale = true;
    bool dirty = true;
    uint32_t localVersion = 1u, worldVersion = 0u, parentWorldVersion = 0u;

    void SetEulerDeg(float pitch, float yaw, float roll) noexcept;
    void RotateLocalEulerDeg(float pitch, float yaw, float roll) noexcept;
    void RotateWorldEulerDeg(float pitch, float yaw, float roll) noexcept;
};
```

### `WorldTransformComponent`

```cpp
struct WorldTransformComponent
{
    Vec3 position{0,0,0};
    Quat rotation = Quat::Identity();
    Vec3 scale{1,1,1};
    Mat4 matrix  = Mat4::Identity();
    Mat4 inverse = Mat4::Identity();
};
```

### `BoundsComponent`

Local + world AABB and bounding sphere used by visibility/culling.

```cpp
struct BoundsComponent
{
    Vec3  centerLocal{0,0,0},  extentsLocal{1,1,1};
    Vec3  centerWorld{0,0,0},  extentsWorld{1,1,1};
    float boundingSphere = 1.f;
    uint32_t lastTransformVersion = 0u;
    bool  localDirty = true;
};
```

Other core components: `ParentComponent`, `ChildrenComponent`, `NameComponent`,
`GuidComponent`, `OBBComponent`, `ColliderComponent` (list of collider shapes, see §16),
`ActiveComponent`, `VisibilityComponent`, `TagComponent`, `FolderComponent` (hierarchy
folder without transform).

---

## 8. Render Components (AddOns)

### `MeshComponent` (`engine`, mesh_renderer AddOn)

```cpp
struct MeshComponent
{
    MeshHandle  mesh;
    bool        visible        = true;
    bool        castShadows    = true;
    bool        receiveShadows = true;
    uint32_t    layerMask      = renderer::LAYER_DEFAULT;
    std::string meshAssetPath;   // "model.glb#mesh/<i>" or "mesh.kmesh"

    MeshComponent() = default;
    explicit MeshComponent(MeshHandle m);
};
```

### `MaterialComponent` (`engine`, mesh_renderer AddOn)

Supports an entity-wide material plus per-submesh slot overrides.

```cpp
struct MaterialComponent
{
    struct SlotOverride
    {
        uint32_t       submeshIndex = 0u;
        MaterialHandle material;
        std::string    materialAssetPath;
        std::string    materialOverrideSource;
    };

    MaterialHandle material;            // entity-wide
    uint32_t       submeshIndex = 0u;
    std::string    materialAssetPath;
    std::string    materialOverrideSource;   // persistent, entity-local material parameters
    std::string    baseColorTexturePath;
    std::vector<SlotOverride> slotOverrides;

    MaterialComponent() = default;
    explicit MaterialComponent(MaterialHandle m);
    const SlotOverride* FindSlotOverride(uint32_t index) const noexcept;   // non-const overload too
};
```

### `CameraComponent` (`engine`, camera AddOn)

```cpp
struct CameraComponent
{
    ProjectionType projection   = ProjectionType::Perspective; // or Orthographic
    float fovYDeg   = 60.f, nearPlane = 0.1f, farPlane = 1000.f;
    float orthoSize = 10.f, aspectRatio = 16.f/9.f;
    uint32_t renderLayer = 0u;
    uint32_t cullingMask = /* all except editor-gizmo layers */;
    bool isMainCamera = false;
    BackgroundMode backgroundMode = BackgroundMode::ClearColor;
    std::array<float,4> clearColor = {0,0,0,1};
};
```

> Cameras do not render themselves. The camera AddOn builds a `RenderView` (§9) from a
> camera entity; the `RenderView` is what `Tick` consumes.

### `LightComponent` (`engine`, lighting AddOn)

```cpp
enum class LightType : uint8_t { Directional, Point, Spot, Area };

struct LightComponent
{
    LightType  type        = LightType::Point;
    Vec3       color       {1,1,1};
    float      intensity   = 1.f;
    float      range       = 10.f;
    float      spotInnerDeg = 15.f, spotOuterDeg = 30.f;
    bool       castShadows = false;
    uint32_t   layerMask   = 0xFFFFFFFFu;
    ShadowSettings shadowSettings;
    float areaWidth = 1.f, areaHeight = 1.f;
    AreaBeam areaBeam = AreaBeam::Rectangle;
    float doorAngleDeg = 88.f, doorLength = 0.2f;
    float areaShadowScale = 0.1f;
    float areaFeather = 0.18f;
};
```

`Krom::CreateAreaLight(name, position, eulerDeg, color, intensity, range, width, height)`
creates a one-sided rectangle facing local −Z. Width and height are in metres,
independent of transform scale. Rotate the entity to aim the panel. Intensity
controls radiance, so increasing its area increases the light it emits. Range
fades from the panel centre. Direct illumination works with GI off.

The renderer integrates the rectangle over the visible hemisphere. The
specular lobe uses an analytic LTC approximation based on
[Heitz et al.](https://eheitzresearch.wordpress.com/415-2/).
The panel has no visible mesh. Emissive materials remain independent.
The editor and CreateAreaLight enable shadows on creation. Forward+ ray
shadows sample a fraction of the visible rectangle. The inspector's Shadow
Softness (`areaShadowScale`) scales both sampling axes. Set 1 for the physical
panel size or 0 for a single point. The default 0.1 sharpens shadows from small
objects without changing direct illumination or GI. This is an artistic
approximation. Map mode uses a cube map from the
centre, also used as fallback while ray tracing is unavailable. Web quality
uses a single visibility ray to the visible centre.

Rectangle limits illumination to the panel footprint with adjustable edge
softness. Open emits into the forward hemisphere. Doors clips the emitting
rectangle against four blades. Longer blades and smaller angles narrow the
spread. The controls follow the [Unreal Rect Light convention](https://dev.epicgames.com/documentation/en-us/unreal-engine/rectangular-area-lights-in-unreal-engine)
with lengths in metres and the fully open stop at 88 degrees.

---

## 9. `renderer::RenderView`

A plain per-frame value type describing the active view. Fill it directly, or let the
camera AddOn produce it from a camera entity.

```cpp
struct RenderView
{
    Mat4 view = Mat4::Identity();
    Mat4 projection = Mat4::Identity();
    Vec3 cameraPosition{0,0,0};
    Vec3 cameraForward{0,0,1};
    Vec3 ambientColor{0.03f,0.03f,0.03f};
    float ambientIntensity = 1.f;
    float nearPlane = 0.1f, farPlane = 1000.f;
    uint32_t debugFlags = 0u;
    uint32_t visibilityLayerMask   = LAYER_ALL;
    uint32_t lightLayerMask        = LAYER_ALL & ~LAYER_EDITOR_PREVIEW_MASK;
    uint32_t lightLayerExcludeMask = LAYER_NONE;
    BackgroundMode backgroundMode = BackgroundMode::ClearColor;
    bool enableBloom = true;
    bool enableShadows = true;
    bool enableAmbientOcclusion = true;
    bool enableDepthPrepass = false;        // main views opt in; runs only if an AddOn needs it
    std::array<float,4> clearColor{0.3f,0.3f,0.3f,1.f};

    // Optional (editor viewport): render the scene into this target at its own size.
    RenderTargetHandle sceneOutputRT;
    TextureHandle      sceneOutputTex;
    uint32_t sceneOutputWidth = 0u, sceneOutputHeight = 0u;

    bool enableSelectionOutline = true;
    bool enableScreenSpaceReflections = true;
};
```

---

## 10. Mesh Data (`engine::assets`)

CPU-side geometry uses **flat float arrays** (not vectors of vec3).

```cpp
struct SubMeshData
{
    std::vector<float>    positions;  // 3 floats per vertex
    std::vector<float>    normals;    // 3 floats
    std::vector<float>    tangents;   // 4 floats (xyz + handedness)
    std::vector<float>    uvs;        // 2 floats
    std::vector<float>    colors;     // 4 floats (RGBA)
    std::vector<uint32_t> indices;
    std::vector<float>    boneWeights; // 4 floats
    std::vector<uint32_t> boneIndices; // 4 uints
    uint32_t              materialIndex = 0u;

    std::vector<uint8_t>  rawInterleavedBytes; // optional .kmesh fast path
    uint32_t              rawVertexStride = 0u;
};

struct MeshAsset : AssetBase
{
    std::vector<SubMeshData>    submeshes;
    std::vector<MaterialHandle> materialHandles; // index == SubMeshData::materialIndex
    GpuUploadStatus gpuStatus{};
    uint64_t geometryRevision = 0u;
    bool generateMissingNormals = true;

    bool HasSkinning() const noexcept;
    void ComputeBounds(Vec3& outMin, Vec3& outMax) const;
};
```

CPU assets (`MeshAsset`, texture assets) live in the `AssetRegistry`; GPU upload is
handled separately by the backend runtime. Loading and importing go through the
**asset pipeline**, not direct renderer calls — see §10.1.

### 10.1 `assets::AssetPipeline`

Connects the asset registry, filesystem, shader-compile path, and GPU upload. You give
it a registry, a device (for upload), and optionally a filesystem; then set the asset
root and register importers.

```cpp
class AssetPipeline
{
public:
    AssetPipeline(AssetRegistry& registry,
                  renderer::IDevice* device = nullptr,
                  platform::IFilesystem* fs = nullptr);   // nullptr: StdFilesystem

    void SetJobSystem(jobs::JobSystem* jobSystem) noexcept;  // optional worker pool for shader caches
    void SetAssetRoot(const std::filesystem::path& root);

    // Importers are format-agnostic; ImportBundle() picks by extension.
    void RegisterMeshImporter(std::unique_ptr<IAssetImporter> importer);
    ImportedAssetBundle ImportBundle(const std::string& path);
    bool HasMeshImporterFor(const std::string& path) const;

    MeshHandle     LoadMesh(const std::string& path);
    TextureHandle  LoadTexture(const std::string& path,
                               TextureLoadRole role = TextureLoadRole::Auto); // Auto, LinearData, NormalMap
    ShaderHandle   LoadShader(const std::string& path,
                              ShaderStage fallbackStage = ShaderStage::Vertex);
    MaterialHandle LoadMaterial(const std::string& path);
    MaterialHandle LoadMaterialSource(const std::string& source);
    bool           LoadScene(const std::string& path, Scene& scene);

    void PollHotReload();             // re-import changed source files
    void BuildPendingShaderCaches();  // compile queued shaders
    void UploadPendingGpuAssets();    // push CPU assets to the GPU

    TextureHandle GetGpuTexture(TextureHandle) const noexcept;
    ShaderHandle  GetGpuShader(ShaderHandle) const noexcept;
};
```

The load functions are `[[nodiscard]]`.

### Typical asset setup

```cpp
assets::AssetRegistry registry;
assets::AssetPipeline pipeline(registry, loop.GetRenderSystem().GetDevice());
pipeline.SetAssetRoot("assets/");
pipeline.RegisterMeshImporter(std::make_unique<addons::gltf::GltfImporter>());

MeshHandle    mesh = pipeline.LoadMesh("models/cube.glb");
TextureHandle tex  = pipeline.LoadTexture("textures/albedo.png");

pipeline.BuildPendingShaderCaches();
pipeline.UploadPendingGpuAssets();   // before the first frame that uses them
```

> Hand the registry to the renderer with `loop.GetRenderSystem().SetAssetRegistry(&registry)`
> so shader and environment resolution can see it. The only shipped mesh importer is
> `engine::addons::gltf::GltfImporter` (`.gltf` / `.glb`); other formats need their own
> `IAssetImporter`.

---

## 11. Materials (`engine::renderer` + material AddOns)

Materials live in a `MaterialSystem`. The ergonomic path is the material AddOns
(`renderer::unlit` / `renderer::lit` / `renderer::pbr`); the low-level path is
`MaterialRuntimeBridge::RegisterMaterial`. In the editor and in projects, materials
normally come from `.mat` files via `AssetPipeline::LoadMaterial`.

### Unlit

```cpp
MaterialSystem ms;
renderer::unlit::UnlitMaterialCreateInfo info{};
info.name = "UnlitTest";
info.vertexShader   = vs;
info.fragmentShader = fs;
info.enableEmissiveMap = true;
info.alphaTest = true;

renderer::unlit::UnlitMaterial mat = renderer::unlit::UnlitMaterial::Create(ms, info);
bool ok = mat.SetBaseColorFactor({0.8f, 0.7f, 0.6f, 1.f});
ok &= mat.SetAlbedo(albedoTexture);
MaterialHandle handle = mat.Handle();
```

> The setters (`SetBaseColorFactor`, `SetEmissiveFactor`, `SetOpacityFactor`,
> `SetAlphaCutoff`, `SetAlbedo`, `SetEmissive`) return `[[nodiscard]] bool`; check the
> result. `UnlitMaterial::Register(ms, info)` returns just the `MaterialHandle`.

### Lit

```cpp
renderer::lit::LitMaterialCreateInfo info{};
info.name = "LitTest";
info.vertexShader = vs; info.fragmentShader = fs; info.shadowShader = shadowVs;
info.specularStrength = 0.6f; info.roughnessFactor = 0.2f;   // defaults 0.25 / 0.65
renderer::lit::LitMaterial mat = renderer::lit::LitMaterial::Create(ms, info);
```

### PBR (master + cached instance permutations)

```cpp
renderer::pbr::PbrMasterMaterial::Config config{};
config.vs = vs; config.fs = fs; config.shadow = shadowVs;
config.shadowFs = shadowPs;        // optional: alpha-tested shadows
config.vertexLayout = layout;

renderer::pbr::PbrMasterMaterial master = renderer::pbr::PbrMasterMaterial::Create(ms, config);

MaterialHandle inst = master.CreateInstance("Inst")
    .BaseColor(albedoTex)
    .Normal(normalTex)
    .Emissive(emissiveTex)
    .Roughness(0.15f)
    .Metallic(0.9f)
    .IBL(true)
    .Build();
```

The builder also offers `Specular`, `Occlusion`, `Opacity`, `DoubleSided`, `AlphaTest`,
and texture/value overloads for the channels. `Build()` derives the permutation flags.

Material descriptors carry feature flags (`MaterialFeatureFlags::PbrMetalRough`,
`BaseColorMap`, `NormalMap`, `MetallicMap`, `RoughnessMap`, `OcclusionMap`, `OrmMap`,
`EmissiveMap`, `OpacityMap`, `IblMap`, `AlphaTest`, `DoubleSided`, `Unlit`,
`MaterialGraph`, …) and a render policy (cull mode, double-sided).
`renderPolicy.cull.doubleSided = true` overrides the cull mode to `None`.

### Low-level registration

```cpp
MaterialDesc desc; desc.name = "LoopMat";
MaterialRuntimeDesc runtime;
runtime.renderPass     = StandardRenderPasses::Opaque();
runtime.vertexShader   = vs;
runtime.fragmentShader = fs;
MaterialHandle h = MaterialRuntimeBridge::RegisterMaterial(ms, std::move(desc), runtime);
```

---

## 12. Post-Processing, Offscreen Rendering, and Environment

KROM has **no** generic "create post-process pass" API. Post effects are either stages
of the standard forward frame (bloom, auto exposure, tonemap, post-AA) or dedicated
AddOns (GTAO, contact shadows, SSR, outline), toggled per view. Per-scene post-process
values (exposure, color grading, bloom) come from the post-process volume components
(`RegisterPostProcessComponents`), which the hosts blend each frame.

### Bloom / Tonemap

Built into the standard forward recipe.

- Bloom must be enabled on the forward feature (`ForwardFeatureConfig::enableBloom = true`,
  plus `bloomThreshold` / `bloomIntensity` / `bloomBlurRadius`); `RenderView::enableBloom`
  then turns it on/off per view.
- Tonemapping runs as the final fullscreen pass. Supply a passthrough tonemap material
  once before the first frame:

```cpp
loop.GetRenderSystem().SetDefaultTonemapMaterial(tonemapMat, materials);
```

  (A fullscreen passthrough shader: no vertex buffer, no depth test.) Operator and
  exposure come from `ForwardFeatureConfig::tonemapSettings`. Auto exposure and post-AA
  (FXAA / SMAA) only run with this built-in tonemap pass. If you instead register your
  own callback under `StandardFrameExecutors::Tonemap` in the `FramePipelineCallbacks`,
  that takes precedence.

### GTAO ambient occlusion

```cpp
std::shared_ptr<renderer::addons::gtao::GtaoGpuResources> gtaoResources;
rs.RegisterFeature(renderer::addons::gtao::CreateGtaoFeature(&gtaoResources));
// gtaoResources lets you tweak GTAO settings at runtime
```

Gated per view by `RenderView::enableAmbientOcclusion`. Contact shadows and SSR follow
the same pattern (`CreateContactShadowFeature(&res)`, `CreateSsrFeature(&res)`).

### Outline (editor selection)

```cpp
rs.RegisterFeature(renderer::addons::outline::CreateOutlineFeature(
    /* getSelected         */ [&]{ return selectedEntity; },
    /* shouldOutlineEntity */ [&](EntityID e){ return IsSelectable(e); }));
```

Renders nothing when no entity is selected. Gated per view by
`RenderView::enableSelectionOutline`.

### Offscreen rendering (render-to-texture)

Use the second `Tick` overload with one or more `OffscreenRenderRequest`s. Each request
renders the world from its own `RenderView` into a render target you allocated from the
device.

```cpp
struct OffscreenRenderRequest
{
    const RenderView*  view = nullptr;
    RenderTargetHandle outputRT;
    TextureHandle      outputTex;
    uint32_t           viewportWidth = 0u;
    uint32_t           viewportHeight = 0u;
    const FramePipelineCallbacks* callbacks = nullptr;
};

// Allocate the target via the device (renderer::IDevice::CreateRenderTarget),
// then pass a span of requests:
OffscreenRenderRequest req{};
req.view = &previewView;
req.outputRT = previewRT;
req.viewportWidth = 512u; req.viewportHeight = 512u;

const OffscreenRenderRequest requests[] = { req };
loop.Tick(world, materials, mainView, timing, callbacks, requests);
```

### Environment / IBL

Image-based lighting is managed by the render system, not a per-frame view field.

```cpp
EnvironmentHandle env = rs.CreateEnvironment(envDesc);   // EnvironmentDesc: mode, intensity, enableIBL, ...
rs.SetActiveEnvironment(env);
// ...
rs.DestroyEnvironment(env);
```

Materials opt into IBL through their feature flags (e.g. PBR `.IBL(true)`, §11).

---

## 13. Minimal Initialization Example

This follows the engine's own end-to-end test (`TestPlatformRenderLoop` in
`tests/test_renderer.cpp`, which uses the `Null` backend).

```cpp
using namespace engine;

// 1. Components.
ecs::ComponentMetaRegistry registry;
RegisterCoreComponents(registry);
RegisterMeshRendererComponents(registry);
RegisterCameraComponents(registry);
RegisterLightingComponents(registry);

// 2. Loop + render features (before Initialize).
renderer::PlatformRenderLoop loop;
auto& rs = loop.GetRenderSystem();
rs.RegisterFeature(addons::mesh_renderer::CreateMeshRendererFeature());
rs.RegisterFeature(addons::lighting::CreateLightingFeature());
rs.RegisterFeature(renderer::addons::forward::CreateForwardFeature());

// 3. Platform, window + device, then initialize.
platform::win32::Win32Platform platform;
if (!platform.Initialize())
    return;

platform::WindowDesc desc{};
desc.width = 1280u; desc.height = 720u; desc.title = "KROM";

events::EventBus bus;                       // optional
renderer::IDevice::DeviceDesc deviceDesc{};
deviceDesc.enableDebugLayer = true;
if (!loop.Initialize(renderer::DeviceFactory::BackendType::DirectX11, platform, desc, &bus, deviceDesc))
    return;

// 4. World + material.
ecs::World world(registry);
renderer::MaterialSystem materials;
// ... register/create a material, obtain MaterialHandle `mat` (§11)
// ... load a mesh, obtain MeshHandle `meshHandle` (§10.1)
// ... and for tonemapping: rs.SetDefaultTonemapMaterial(tonemapMat, materials) (§12)

// 5. A renderable entity.
EntityID e = world.CreateEntity();
world.Add<TransformComponent>(e);
world.Add<WorldTransformComponent>(e);
world.Add<MeshComponent>(e, MeshComponent{meshHandle});
world.Add<MaterialComponent>(e, MaterialComponent{mat});
world.Add<BoundsComponent>(e, BoundsComponent{
    .centerWorld={0,0,0}, .extentsWorld={0.5f,0.5f,0.5f}, .boundingSphere=0.87f});

// 6. View + frame loop.
renderer::RenderView view{};
view.view           = Mat4::LookAtRH({0,0,-5}, {0,0,0}, Vec3::Up());
view.projection     = Mat4::PerspectiveFovRH(60.f * math::DEG_TO_RAD, 16.f/9.f, 0.1f, 100.f);
view.cameraPosition = {0,0,-5};
view.cameraForward  = {0,0,1};

platform::StdTiming timing;
while (!loop.ShouldExit())
{
    if (!loop.Tick(world, materials, view, timing))
        break;
}

loop.Shutdown();
platform.Shutdown();
```

---

## 14. Minimal ECS Render Path

For a visible renderable entity you need (core + mesh_renderer components):

- `TransformComponent`
- `WorldTransformComponent`
- `MeshComponent` (with a valid `MeshHandle`)
- `MaterialComponent` (with a valid `MaterialHandle`)
- `BoundsComponent`

For the active view, either:

- fill a `RenderView` by hand (matrices + camera position/forward), **or**
- create a camera entity (`TransformComponent`, `WorldTransformComponent`,
  `CameraComponent` with `isMainCamera = true`) and let the camera AddOn build the
  `RenderView`.

And — required for anything to appear — the matching **component metas** and **render
features** must be registered before `Initialize` (§5, §6).

---

## 15. Scripts (`engine::script`, script AddOn)

Scripts are C++ classes derived from `ComponentScript`. All callbacks are optional.

```cpp
class ComponentScript
{
public:
    virtual void OnStart  (IScriptContext&) {}
    virtual void OnUpdate (IScriptContext&) {}
    virtual void OnDestroy(IScriptContext&) {}

    // Once per fixed physics step (default 1/60 s), after all OnUpdate calls of
    // the frame and before the step: 0..n times per frame depending on the frame
    // rate. ctx.DeltaTime() is the fixed step. Only for started scripts; stops at
    // time scale 0.
    virtual void OnFixedUpdate(IScriptContext&) {}

    // Trigger volumes (OBBComponent::isTrigger): called on both sides;
    // 'other' is the hierarchy root of the other side.
    virtual void OnTriggerEnter(IScriptContext&, EntityID other) {}
    virtual void OnTriggerExit (IScriptContext&, EntityID other) {}

    // Physics contacts (physics AddOn): called on both bodies, delivered in the
    // frame after the physics step, during the script phase.
    virtual void OnCollisionEnter(IScriptContext&, EntityID other) {}
    virtual void OnCollisionExit (IScriptContext&, EntityID other) {}

    // Events from other scripts (ctx.SendEvent / ctx.BroadcastEvent).
    virtual void OnEvent(IScriptContext&, const ScriptEvent& event) {}

    // Once per frame after all OnUpdate calls, the physics (including the
    // interpolated pose) and animation, before the TransformSystem. The place
    // for cameras and anything that follows a physics-driven or animated
    // object: GetWorldPosition/GetRotation return its pose of this frame.
    // ctx.DeltaTime() as in OnUpdate. Only for started scripts.
    virtual void OnLateUpdate(IScriptContext&) {}
};
```

### `IScriptContext` — the gameplay API

Every entity parameter is optional; `NULL_ENTITY` (the default) means the script's own
entity. Without runtime services (e.g. in tests or `OnDestroy`) all helpers return neutral
values.

| Area | Functions |
| --- | --- |
| Frame | `DeltaTime()` (scaled frame delta; the fixed step inside `OnFixedUpdate`), `IsFixedStep()`, `GetEntity()` |
| Time | `Time()`, `UnscaledTime()`, `UnscaledDeltaTime()`, `FixedDeltaTime()`, `FrameCount()`, `GetTimeScale()`, `SetTimeScale(scale)` — 0 pauses (OnUpdate keeps running with delta 0, physics and `OnFixedUpdate` stop), 0.5 is slow motion; clamped to [0, 100], applies from the next frame; `Get/SetPhysicsInterpolation(enabled)` (see §16) |
| Components | `Get<T>(e)`, `Has<T>(e)`, `Add<T>(e, args...)`, `FindEntity(name)`, `GetRoot(e)` |
| Transform (local space, marks dirty) | `Get/SetPosition`, `Translate(delta, Space)`, `Get/SetRotation`, `SetRotationEulerDeg`, `RotateEulerDeg(..., Space)`, `Get/SetScale`, `Forward/Right/Up` (forward = −Z), `GetWorldPosition`, `GetWorldRotation` |
| Hierarchy | `SetParent(parent, keepWorldTransform, e)` (`NULL_ENTITY` as parent: root again), `GetParent(e)`, `FindChild(name, parent)` — see "Attaching objects to bones" |
| Input | `KeyDown/KeyHit/KeyReleased`, `MouseButtonDown/MouseButtonHit`, `MouseDelta`, `MouseScroll`, `Axis(negative, positive)` |
| Queries | `Raycast(origin, dir, maxDist, outHit, ignoreSelf)`, `OverlapSphere`, `OverlapBox` — box colliders and mesh bounds (axis-aligned approximation); results are hierarchy roots |
| Physics query | `PhysicsRaycast(origin, dir, maxDist, outHit, ignoreSelf)` — exact collider shapes via the physics AddOn (rotated boxes, spheres, capsules, compound bodies, characters); hits only objects with collision; `outHit.entity` is the body entity |
| World changes | `InstantiatePrefab(path, pos, rot, scale)`, `Destroy(e)`, `LoadScene(path or index)`, `LoadSceneAdditive(path)` — destroy and scene loads are deferred until all scripts ran |
| Physics | `AddForce(force, e)`, `AddImpulse(impulse, e)`, `SetVelocity(velocity, e)`, `GetVelocity(e)` — see *Forces and the frame rate* below |
| Character | `SetMoveVelocity(velocity, e)`, `Jump(speed, e)`, `IsGrounded(e)` (see §16) |
| Audio | `PlayAudio(e)`, `StopAudio(e)`, `IsAudioPlaying(e)`, `PlayOneShot(path, volume)`, `PlayOneShotAt(path, pos, volume)` (see §18) |
| Events | `SendEvent(target, name, value, vector, text)`, `BroadcastEvent(name, value, vector, text)` |

### Forces and the frame rate

Physics runs in fixed steps of 1/60 s; frames and steps do not line up (at 144 FPS most
frames have no step, at 30 FPS each frame has two). For that reason:

- **Continuous forces** (thrust, wind, buoyancy) belong in `OnFixedUpdate`. There
  `AddForce` acts over exactly that step.
- Outside `OnFixedUpdate` (`OnUpdate`, callbacks) `AddForce` is applied as the impulse
  `force * DeltaTime()`. The total impulse per second is then the same at every frame rate.
- One-off pushes (jump, explosion) are impulses: `AddImpulse`, anywhere.

```cpp
void OnFixedUpdate(engine::script::IScriptContext& ctx) override
{
    if (ctx.KeyDown(Krom::Key::Space))
        ctx.AddForce({0.f, thrust, 0.f});   // N, over this 1/60 s step
}
```

`OnFixedUpdate` sees the true physics pose; `OnUpdate` sees the pose interpolated for
display (see §16, *Interpolation*).

### Attaching objects to bones

An imported figure has one object per bone in the hierarchy (named like the bone). An
animator with a controller moves these objects with the pose, so everything below a bone
object follows the bone: a weapon below the hand, an empty object at the muzzle as a
named point. In the editor this is a drag in the hierarchy; a script does the same:

```cpp
void OnStart(engine::script::IScriptContext& ctx) override
{
    hand   = ctx.FindChild("mixamorig:RightHand");   // bone object of this figure
    weapon = ctx.InstantiatePrefab("Prefabs/Rifle.prefab");
    ctx.SetParent(hand, false, weapon);              // local values stay: zero sits on the bone
    muzzle = ctx.FindChild("Muzzle", weapon);        // empty object in the prefab
}

void OnLateUpdate(engine::script::IScriptContext& ctx) override
{
    // After the animation of this frame: where the muzzle is and where it points.
    const auto origin    = ctx.GetWorldPosition(muzzle);
    const auto direction = ctx.GetWorldRotation(muzzle).Rotate({0.f, 0.f, -1.f});
}
```

`SetParent(parent, true, e)` keeps the object where it is in the world,
`SetParent(NULL_ENTITY, true, e)` drops it. Bone objects are written by the animation
every frame while it plays, so move the attached object, not the bone object. A figure
without bone objects in the scene (only the skinned mesh) has nothing to attach to.

### Events between scripts

Scripts talk to each other without knowing each other's classes:

```cpp
// Button: an Entity field 'door' is assigned in the inspector.
ctx.SendEvent(door, "open", /*value*/ 2.f);   // only the door's scripts
ctx.BroadcastEvent("alarm");                   // every script in the scene

// Door:
void OnEvent(engine::script::IScriptContext& ctx, const engine::script::ScriptEvent& e) override
{
    if (e.name == "open")
        openSpeed = e.value;
}
```

`ScriptEvent` carries `name`, `sender`, `target` (`NULL_ENTITY` for broadcasts) and the
optional payload `value`, `vector`, `text`. Events are delivered in the same frame after
all `OnUpdate` calls; events raised while handling an event arrive in the next frame, so
event chains cannot loop forever within a frame.

```cpp
class Jumper final : public engine::script::ComponentScript
{
public:
    float jumpImpulse = 5.f;

    void OnUpdate(engine::script::IScriptContext& ctx) override
    {
        if (ctx.KeyHit(Krom::Key::Space))
            ctx.AddImpulse({0.f, jumpImpulse, 0.f});
    }

    void OnCollisionEnter(engine::script::IScriptContext& ctx, engine::EntityID other) override
    {
        if (ctx.GetVelocity().Length() > 8.f)
            ctx.Destroy();
    }
};
```

### Registration

The editor reads the script headers (`.hpp` / `.h`) under `Assets/Scripts` as text:

- A class at global scope that derives directly from `engine::script::ComponentScript`
  is a script.
- Each public variable of type `float`, `int`, `bool`, `engine::math::Vec3`,
  `std::string` or `engine::EntityID` is a field: it is shown in the inspector and
  saved with the scene. Private and protected variables are not fields.
- `KROM_HIDE float cached = 0.f;` keeps a public variable from becoming a field.
- `KROM_PREFAB std::string effect;` makes a string a prefab reference.

This is a text scan, not a compiler: declare one variable per statement
(`float a, b;` is skipped), and use the types by name rather than through an alias.
Classes inside a namespace and classes that derive from a script base class of your
own are not found automatically.

The older marker comments still work and cover those cases. A class that has them
gets exactly the fields they list:

```cpp
// KROM_SCRIPT(Jumper)
// KROM_FIELD(Jumper, jumpImpulse, Float)
```

From this the editor generates `generated/ScriptBindings.cpp`, which defines
`KromRegisterGameScripts`. By hand:

```cpp
script::ScriptRegistry registry;
registry.Register<Jumper>("Jumper");
registry.RegisterField<Jumper>("Jumper", "jumpImpulse",
                               script::ScriptFieldType::Float, &Jumper::jumpImpulse);
```

Field types: `Float`, `Int`, `Bool`, `Vec3`, `String`, `Prefab`, `Entity`. Registered fields
appear in the editor inspector and are stored in scenes and prefabs.

### `ScriptServices`

What the runtime hands to `ScriptList::Update` / `ScriptList::FixedUpdate` each frame;
every member is optional: `world`, `input`, `instantiatePrefab`, `pendingDestroy`,
`sceneQueries`, `pendingSceneLoad`, `physics` (`IPhysicsService*`), `audio`,
`pendingEvents`, `clock` (`ScriptClock*`: scaled/unscaled delta and time, fixed delta,
frame count, time scale, physics interpolation).

From `krom.h` the same settings are reachable outside scripts: `SetTimeScale(scale)` /
`GetTimeScale()` and `SetPhysicsInterpolation(enabled)` / `GetPhysicsInterpolation()`.
These free functions exist only in the runtime. Project scripts are also compiled into the
editor (for the inspector), which does not link the `krom.h` implementation — so scripts
must use the context (`ctx.SetTimeScale`, `ctx.SetPhysicsInterpolation`), never `Krom::`
functions, or the editor fails to link.

---

## 16. Physics (`engine` / `engine::physics`, physics AddOn)

Requires `KROM_WITH_PHYSICS=ON` (default). Jolt Physics is fetched by CMake on the first
configure. Components and serialization (`engine_physics_data`) are always available;
only the simulation (`engine_physics`) depends on Jolt.

### Components (`addons/physics/PhysicsComponents.hpp`)

```cpp
enum class RigidBodyType : uint8_t { Static, Dynamic, Kinematic };

struct RigidBodyComponent
{
    RigidBodyType type = RigidBodyType::Dynamic;
    bool  enabled        = true;    // false: body and its colliders are ignored
    float mass           = 1.f;     // kg, Dynamic only
    float friction       = 0.5f;
    float restitution    = 0.f;
    float linearDamping  = 0.05f;
    float angularDamping = 0.05f;
    float gravityScale   = 1.f;
    bool  lockRotationX = false, lockRotationY = false, lockRotationZ = false;
};

void RegisterPhysicsComponents(ecs::ComponentMetaRegistry&);
```

Collision shapes are the core `ColliderComponent` (`ecs/Components.hpp`): any number of
boxes, spheres and capsules on one entity, all in entity-local space.

```cpp
enum class ColliderShapeType : uint8_t { Box, Sphere, Capsule };
enum class ColliderAxis : uint8_t { X, Y, Z };

struct ColliderShape
{
    ColliderShapeType type = ColliderShapeType::Box;
    Vec3         centerOffset;
    Quat         orientation = Quat::Identity();
    Vec3         halfExtents{0.5f, 0.5f, 0.5f};  // Box
    float        radius = 0.5f;                  // Sphere, Capsule (largest scale axis)
    float        height = 2.f;                   // Capsule: total height including both caps
    ColliderAxis axis   = ColliderAxis::Y;        // Capsule
};

struct ColliderComponent
{
    std::vector<ColliderShape> shapes;
    bool showInEditor = true;
};
```

Trigger zones stay `OBBComponent` with `isTrigger = true`. A solid `OBBComponent`
(`isTrigger = false`) still collides as a single box. Scenes and prefabs that stored one,
or the former `SphereColliderComponent` / `CapsuleColliderComponent`, load as a
`ColliderComponent`.

**Body rule.** The topmost `RigidBodyComponent` of a hierarchy owns every collider shape on
its entity and on its children; together they form one compound body, and only the
rigid-body entity's transform is written by physics. Colliders without a rigid body in
their hierarchy are static obstacles. A rigid body nested below another one is ignored
(with a warning).

### `physics::PhysicsWorld` (`addons/physics/PhysicsWorld.hpp`)

```cpp
struct PhysicsSettings
{
    math::Vec3 gravity{0.f, -9.81f, 0.f};
    float      fixedTimeStep = 1.f / 60.f;
    uint32_t   maxSubSteps   = 4u;
    uint32_t   maxBodies     = 16384u;
    uint32_t   workerThreads = 0u;     // 0 = automatic (max. 4)
};

struct CollisionEvent { EntityID a; EntityID b; bool enter; };

class PhysicsWorld
{
public:
    bool Initialize(const PhysicsSettings& settings = {});
    void Shutdown();

    void     Update(ecs::World& world, float dt);   // Sync + Step + WriteBack
    void     Sync(ecs::World& world);
    uint32_t Step(float dt);                         // own accumulator; returns executed fixed steps
    void     StepFixed(uint32_t remainingInFrame = 1u); // exactly one fixed step
    void     WriteBack(ecs::World& world, float alpha = 1.f); // alpha < 1: interpolated pose
    float    FixedTimeStep() const noexcept;
    uint32_t MaxSubSteps() const noexcept;
    void     Reset();                                // drop all bodies (scene change)

    bool AddForce(EntityID entity, const math::Vec3& force);
    bool AddImpulse(EntityID entity, const math::Vec3& impulse);
    bool SetLinearVelocity(EntityID entity, const math::Vec3& velocity);
    bool GetLinearVelocity(EntityID entity, math::Vec3& outVelocity) const;
    bool GetBodyPose(EntityID entity, math::Vec3& outPosition, math::Quat& outRotation) const;

    // Exact ray cast against all bodies; ignoreEntity (or one of its collider
    // children) hides that body. Uses the state of the last Sync.
    bool Raycast(const math::Vec3& origin, const math::Vec3& direction, float maxDistance,
                 collision::RaycastHit& outHit, EntityID ignoreEntity = NULL_ENTITY) const;

    std::vector<CollisionEvent> TakeCollisionEvents();
    size_t BodyCount() const noexcept;
    bool   HasBody(EntityID entity) const noexcept;
};
```

- Commands accept the rigid-body entity or one of its collider children and act on
  dynamic bodies only (`false` for static/kinematic bodies). If the body does not exist yet
  (spawned this frame), the command is queued and applied after the next `Sync`.
- A transform set from outside (script, editor) teleports a dynamic body; kinematic bodies
  move towards their transform; static bodies follow it directly.
- Collision events: one enter and one exit per body pair, also for compound bodies.
  Removing a body produces exit events; `Reset()` drops everything silently.

### Fixed steps and interpolation

The runtime clocks physics itself (`core/FixedTimestep.hpp`) so that it can call
`OnFixedUpdate` between steps:

```text
Sync
for each due fixed step:  WriteBack (true pose) → OnFixedUpdate → Sync → StepFixed
WriteBack(alpha)
```

`StepFixed(remainingInFrame)` spreads kinematic targets over the remaining steps of
the frame. With interpolation on (default, `SetPhysicsInterpolation`), the final
`WriteBack` blends between the pose before and after the last step using
`alpha = accumulator / fixedTimeStep`. Bodies and characters then move every frame even
on monitors above 60 Hz, at the cost of up to one step (16.7 ms) of display delay.
Setting only the rotation (or only the position) of an interpolated dynamic body from a
script keeps the other part at the true physics pose. Teleports are not interpolated.
`Update(world, dt)` keeps the old behaviour (no interpolation, no callbacks).

### Moving script-controlled bodies

Move a dynamic body with `SetVelocity` / `AddForce`, not with `SetPosition` /
`Translate`. Setting the position every frame teleports the body into obstacles; the
solver pushes it back out, which shows up as jitter and drift. For a character or a flying
camera use a dynamic body with `gravityScale = 0` (if it should fly) and all rotation axes
locked.

### Character controller

For player characters and NPCs use a `CharacterControllerComponent` instead of a rigid
body. It wraps Jolt's `CharacterVirtual`: the character walks over ground, slopes and
steps, sticks to the floor when walking downhill, and pushes dynamic objects away, but it
never rolls or tips over.

```cpp
struct CharacterControllerComponent
{
    bool  enabled      = true;
    float radius       = 0.3f;
    float height       = 1.8f;    // total height including both caps
    float maxSlopeDeg  = 50.f;    // steeper surfaces do not count as ground
    float stepHeight   = 0.4f;    // steps up to this height are climbed
    float mass         = 70.f;    // how strongly dynamic objects are pushed
    float gravityScale = 1.f;
    bool  showInEditor = true;
};
```

- The shape is an upright capsule; the entity origin is at the feet.
- Physics writes only the **position** back. Rotation (facing) stays with the script.
- Colliders in the hierarchy of a character are ignored.
- An internal kinematic body makes the character visible to other bodies and to
  collision events.

```cpp
void OnUpdate(engine::script::IScriptContext& ctx) override
{
    const engine::math::Vec3 input{ ctx.Axis(Krom::Key::A, Krom::Key::D), 0.f,
                                    -ctx.Axis(Krom::Key::S, Krom::Key::W) };
    ctx.SetMoveVelocity(ctx.GetRotation().Rotate(input) * 4.f);   // m/s, Y ignored
    if (ctx.KeyHit(Krom::Key::Space) && ctx.IsGrounded())
        ctx.Jump(5.f);
}
```

`PhysicsWorld` counterparts: `SetCharacterMove`, `CharacterJump`, `IsCharacterGrounded`,
`HasCharacter`, `CharacterCount`; `GetLinearVelocity` also works for characters. The move
velocity stays active until it is set again; a jump requested while airborne is dropped.

### Serialization

```cpp
physics::RegisterPhysicsSerializationHandlers(serializer);
physics::RegisterPhysicsDeserializationHandlers(deserializer);
```

`Write…Fields` / `Read…Fields` in `PhysicsSerialization.hpp` expose the same field format
for other containers; prefabs use them.

---

## 17. Scenes and Prefabs

### Scene serialization (`engine::serialization`)

```cpp
serialization::SceneSerializer serializer(world);
serializer.RegisterDefaultHandlers();                       // core components
addons::camera::RegisterCameraSerializationHandlers(serializer);
addons::lighting::RegisterLightingSerializationHandlers(serializer);
addons::mesh_renderer::RegisterMeshRendererSerializationHandlers(serializer);
script::RegisterScriptSerializationHandlers(serializer);
physics::RegisterPhysicsSerializationHandlers(serializer);
const std::string json = serializer.SerializeToJson("Level");

serialization::SceneDeserializer deserializer(world);
deserializer.RegisterDefaultHandlers();
// ... matching Register<AddOn>DeserializationHandlers(deserializer) calls ...
const serialization::DeserializeResult result = deserializer.DeserializeFromJson(json);
```

Each AddOn registers handlers for its own components; component types without a
registered handler are skipped. The component meta of every type in the file must be
registered in the world's `ComponentMetaRegistry`.

### Prefabs (`engine::addons::prefab`)

```cpp
PrefabAsset BuildPrefabFromWorldEntity(const ecs::World& world, EntityID root,
                                       const std::string& name = {},
                                       const assets::AssetRegistry* registry = nullptr,
                                       const script::ScriptRegistry* scriptRegistry = nullptr);

PrefabInstance InstantiatePrefab(ecs::World& world, const PrefabAsset& prefab,
                                 const PrefabInstantiateOptions& options = {});

std::string SerializePrefabToJson(const PrefabAsset& prefab);
bool DeserializePrefabFromJson(const std::string& json, assets::AssetRegistry& registry,
                               PrefabAsset& outPrefab, std::string* outError = nullptr);
```

A prefab stores per entity: transform, mesh and material references, bounds, box
collision, skeleton/animation, scripts with field values, physics components (rigid
body, sphere, capsule, character controller) and audio components.
`PrefabInstance::entities[i]` corresponds to `PrefabAsset::records[i]`.

---

## 18. Audio (`engine` / `engine::audio`, audio AddOn)

Requires `KROM_WITH_AUDIO=ON` (default). [miniaudio](https://github.com/mackron/miniaudio)
(single header, public domain / MIT-0) is fetched by CMake on the first configure. Like
physics, the AddOn is split: `engine_audio_data` (components, serialization) is always
available, `engine_audio` (playback) contains miniaudio privately.

### Components (`addons/audio/AudioComponents.hpp`)

```cpp
struct AudioSourceComponent
{
    std::string clipPath;            // relative to the project's asset root
    float volume      = 1.f;
    float pitch       = 1.f;
    bool  loop        = false;
    bool  playOnStart = true;
    bool  spatial     = true;        // false: 2D (music, UI)
    float minDistance = 1.f;         // full volume up to this distance
    float maxDistance = 50.f;        // no further attenuation beyond
};

struct AudioListenerComponent { float volume = 1.f; };   // usually on the camera

void RegisterAudioComponents(ecs::ComponentMetaRegistry&);
```

Supported formats: WAV, MP3, OGG (Vorbis), FLAC. Without a listener the scene is heard
from the world origin.

### `audio::AudioSystem` (`addons/audio/AudioSystem.hpp`)

```cpp
struct AudioSettings { bool noDevice = false; float masterVolume = 1.f; };

class AudioSystem
{
public:
    bool Initialize(const AudioSettings& settings = {});
    void Shutdown();
    void SetAssetRoot(const std::filesystem::path& assetRoot);
    void Update(ecs::World& world);       // after the TransformSystem
    void StopAll();                       // scene change

    bool Play(EntityID entity);           // restart the entity's source
    bool Stop(EntityID entity);
    bool IsPlaying(EntityID entity) const;
    bool PlayOneShot(std::string_view clipPath, float volume = 1.f);
    bool PlayOneShotAt(std::string_view clipPath, const math::Vec3& position, float volume = 1.f);
    void SetMasterVolume(float volume);
};
```

- `Update` loads sources lazily, applies volume/pitch/loop/distances, follows the entity's
  world position, starts `playOnStart` sources once, and frees one-shots that finished.
- A file that fails to load is reported once and not retried until `clipPath` changes.
- If no audio device is available, `Initialize` fails with a warning and the game runs
  without sound. `noDevice = true` runs the system without output (tests, servers).

Scripts use `PlayAudio` / `StopAudio` / `IsAudioPlaying` / `PlayOneShot` /
`PlayOneShotAt` through `script::IAudioService` (§15). In the editor, audio files appear
in the asset browser and can be dragged onto an audio source; playback happens in the
runtime started by *Play*.
