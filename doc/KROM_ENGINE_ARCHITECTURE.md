# KROM ENGINE ARCHITECTURE

## Overview

KROM is a modular C++ 3D engine built around a clear separation between runtime control,
scene state, frame extraction, frame preparation, frame graph compilation and backend
execution.

The core design is straightforward: the engine does not mix gameplay-facing scene data,
visibility processing and low-level draw execution into one large rendering path.
Instead, scene state is stored in the ECS, extracted into render-facing data, prepared
into frame-local workloads, compiled into an executable frame graph and then submitted
through the active rendering backend.

That separation is one of the defining strengths of the engine.

Scene state lives in `ecs::World`. Higher-level scene helpers such as `Scene` build on
top of that world. The renderer does not treat ECS data as immediate draw input. It
first converts relevant world state into dedicated render structures
(`RenderSceneSnapshot` / `RenderSceneStorage`), then builds draw queues and graph data,
and finally executes the prepared frame through the backend interfaces.

This gives the engine a stable and understandable architecture. Scene code can evolve
without rewriting the backend layer, rendering features can be added without collapsing
the runtime structure, and backend-specific execution remains isolated behind a clean
interface.

> All type names and signatures below are taken from the current headers; listings are
> shortened to the relevant members. Namespaces: runtime/renderer types are in
> `engine::renderer`, ECS in `engine::ecs`, scene helpers in `engine`, the render graph
> in `engine::rendergraph`, jobs in `engine::jobs`, and features in `engine::addons::*` /
> `engine::renderer::addons::*`.

## Architecture Overview

The following diagram shows the internal structure of the engine from the runtime layer
down to backend execution.

```text
Engine host (krom.h runtime, editor, tool)
  -> JobSystem (worker pool, lent to the renderer, asset pipeline and scripts)
  -> ecs::World / Scene / MaterialSystem (passed into Tick / RenderFrame)
  -> GameSimulation (scripts, physics, animation, audio, particles)
PlatformRenderLoop
  -> RenderSystem
      -> RenderFrameOrchestrator
          -> FrameExtractionStage
          -> FrameConstantStage
          -> FrameShaderStage
          -> FrameUploadStage
          -> FrameGraphStage
          -> FrameExecutionStage
      -> FeatureRegistry
      -> RenderPassRegistry
      -> ShaderRuntime
      -> GpuResourceRuntime
      -> EnvironmentSystem
      -> RenderSceneSnapshot (last frame)
          -> ECSExtractor
          -> RenderSceneStorage (RenderWorld = legacy facade)
      -> Backend Interfaces
          -> IDevice
          -> ISwapchain
          -> ICommandList
          -> IFence
```

---

## High-Level Structure

```text
PlatformRenderLoop
  -> RenderSystem
      -> RenderFrameOrchestrator
          -> FrameExtractionStage
          -> FrameConstantStage / FrameShaderStage / FrameUploadStage
          -> FrameGraphStage
          -> FrameExecutionStage
      -> FeatureRegistry
      -> ShaderRuntime
      -> GpuResourceRuntime
      -> RenderSceneStorage
      -> IDevice / ISwapchain / ICommandList / IFence
```

At runtime, `PlatformRenderLoop` drives the outer loop and platform interaction.
`RenderSystem` owns the renderer-facing runtime state. `RenderFrameOrchestrator`
executes the frame pipeline stage by stage. The backend interfaces execute the compiled
result on the active graphics API.

That gives the engine a clean top-down flow:

- platform and window control at the top
- renderer orchestration in the middle
- backend execution at the bottom

---

## Runtime Layer

The runtime entry layer is `PlatformRenderLoop`.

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
    // + overload taking std::span<const OffscreenRenderRequest>

    void SetPreRenderCallback(std::function<void(float dt)> cb);
};
```

This class owns the outer application flow:

- platform hookup (the platform itself is initialized by the host)
- window creation
- event pumping
- resize handling
- the pre-render callback (game-side systems: animation, physics, AI)
- per-frame renderer execution

It is intentionally kept focused. Platform and lifecycle concerns stay outside the
renderer so that rendering code does not get polluted with windowing and host logic.

> `FramePipelineCallbacks` lives in `engine::renderer` (declared in
> `RenderPipelineTypes.hpp`), not in the `rendergraph` namespace.

---

## Renderer Core

The central renderer-facing runtime object is `RenderSystem`.

```cpp
class RenderSystem
{
public:
    void SetJobSystem(jobs::JobSystem* jobSystem) noexcept;   // before Initialize
    bool Initialize(DeviceFactory::BackendType backend,
                    platform::IWindow& window,
                    const platform::WindowDesc& windowDesc = {},
                    events::EventBus* eventBus = nullptr,
                    const IDevice::DeviceDesc& deviceDesc = {});
    void Shutdown();

    void HandleResize(uint32_t width, uint32_t height);
    bool RenderFrame(const ecs::World& world,
                     const MaterialSystem& materials,
                     const RenderView& view,
                     const platform::IPlatformTiming& timing,
                     const FramePipelineCallbacks& callbacks = {});
    // + overload taking std::span<const OffscreenRenderRequest>

    bool RegisterFeature(std::unique_ptr<IEngineFeature> feature); // before Initialize only
    const RenderStats& GetStats() const noexcept;
    const RenderSceneSnapshot& GetRenderSnapshot() const noexcept;
};
```

`RenderSystem` is the CPU-side owner of the renderer. It manages the persistent
rendering subsystems and delegates the actual per-frame build and execution to
`RenderFrameOrchestrator`.

Important owned systems include:

- `FeatureRegistry`
- `ShaderRuntime`
- `GpuResourceRuntime`
- `EnvironmentSystem` (IBL)
- `RenderPassRegistry`
- `RenderFrameOrchestrator`
- `GpuPassProfiler` (optional GPU pass timings)
- the last `RenderSceneSnapshot`
- backend objects such as `IDevice`, `ISwapchain`, graphics/compute/transfer
  `ICommandList`s and the frame `IFence`

The `JobSystem` is **not** owned by `RenderSystem`: the host lends it through
`SetJobSystem()` (see *Parallelism Model*); without one, the renderer runs its jobs on the
calling thread. Likewise the ECS world and the `MaterialSystem` belong to the
application, which passes them in per frame.

That is a healthy split. `RenderSystem` owns renderer lifetime and major services, while
frame assembly itself is handled by dedicated stage logic inside the orchestrator.

---

## Frame Orchestration

Per-frame execution is coordinated by `RenderFrameOrchestrator`.

```cpp
class RenderFrameOrchestrator
{
public:
    bool Execute(const RenderFrameOrchestratorContext& context,
                 RenderFrameExecutionState& state);
};
```

This is a major structural advantage of the engine.

The frame is not buried inside one giant render function. Instead, it is processed
through explicit stages and tracked through `RenderFrameExecutionState`, which carries a
`FrameStageStatus` per step plus the typed result of each stage.

The tracked steps (in order) are:

- extraction
- frame constants (prepare-frame)
- shader request collection
- material request collection
- queue building
- upload request collection
- shader commit
- material commit
- upload commit
- frame graph build
- execution

`RenderFrameExecutionState::Succeeded()` and `FirstFailure()` make the whole frame
inspectable: a failure reports exactly which stage stopped the frame. This makes the
renderer far easier to understand, debug and extend than a monolithic one-pass
architecture.

> The orchestrator context (`RenderFrameOrchestratorContext`) is what wires the stages
> to the backend for the frame: device, swapchain, command lists, fence, gpu/shader
> runtimes, render pass and feature registries, job system, default tonemap material,
> output target, GPU pass profiler, and begin/end/present flags (the same context drives
> both the main frame and offscreen render requests).

---

## ECS as Scene Foundation

Scene state is fundamentally ECS-driven. The core world container is `ecs::World`.

```cpp
class World
{
public:
    explicit World(ComponentMetaRegistry& registry);   // no default ctor

    EntityID CreateEntity();
    void DestroyEntity(EntityID id);
    bool IsAlive(EntityID id) const noexcept;

    template<typename T, typename... Args> T& Add(EntityID id, Args&&...);
    template<typename T> T*   Get(EntityID id) noexcept;
    template<typename T> bool Has(EntityID id) const noexcept;
    template<typename... Ts, typename Func> void View(Func&& func);
};
```

The ECS is not just a convenience layer. It is the primary source of truth for the
scene.

Its implementation supports:

- entity lifecycle management
- archetype-based chunked storage
- typed component access
- efficient iteration through views (matched by component signature)
- controlled read phases (`ScopedReadPhase`) for safer concurrent world access

That design is important because the rendering pipeline depends on stable and structured
scene data rather than ad hoc scene traversal.

---

## Scene Layer

The higher-level scene helper is `Scene`.

```cpp
class Scene
{
public:
    explicit Scene(ecs::World& world);

    EntityID CreateEntity(std::string_view name = "Entity");
    void SetParent(EntityID child, EntityID parent);
    void DetachFromParent(EntityID child);

    void Update(jobs::JobSystem& js);
    void PropagateTransforms();
    void SetLocalPosition(EntityID id, const math::Vec3& pos) noexcept;
    void SetLocalRotation(EntityID id, const math::Quat& rot) noexcept;
    void SetLocalScale(EntityID id, const math::Vec3& scale) noexcept;
    void DestroyEntity(EntityID id);
    EntityID FindByName(std::string_view name) const;
};
```

`Scene` is a convenience layer built on top of `ecs::World`.

Its responsibilities include:

- entity naming
- hierarchy management (`ParentComponent` / `ChildrenComponent`, root list)
- transform propagation (it owns a `TransformSystem` and `BoundsSystem`)
- scene-level creation and destruction helpers

That means the ECS remains the actual data foundation, while `Scene` provides a more
ergonomic way to work with scene structure.

---

## Extraction Boundary

One of the most important architectural boundaries in KROM is the split between live
scene state and render-facing frame data.

This happens through:

- `RenderSceneSnapshot` — the read-facing handle to one frame's extracted scene
- `ECSExtractor` — pulls relevant world state into render structures
- `RenderSceneStorage` — owns the extracted proxies, per-feature frame data and built
  draw queues for the frame

The renderer does not work directly on mutable ECS state while preparing GPU work.
Instead, it first extracts the relevant frame data into a dedicated render
representation.

```cpp
// Owns extracted renderables, feature frame data, and built draw queues for one frame.
class RenderSceneStorage
{
public:
    void AddRenderablesBulk(std::vector<RenderProxy> proxies);

    void BuildDrawLists(const math::Mat4& view,
                        const math::Mat4& viewProj,
                        float nearZ, float farZ,
                        const MaterialSystem& materials,
                        const RenderPassRegistry& renderPassRegistry,
                        uint32_t layerMask = 0xFFFFFFFFu,
                        jobs::JobSystem* jobSystem = nullptr);

    const std::vector<RenderProxy>& GetProxies() const noexcept;
    RenderQueue&        GetQueue() noexcept;
    RenderExtractionView GetExtractionView() noexcept;   // write side (features)
    RenderFrameDataView  GetFrameDataView() const noexcept; // read side

    template<typename T> T& GetOrCreateFeatureData(std::string_view name);
    template<typename T> T* GetFeatureData() noexcept;
};
```

> **`RenderWorld` is now a legacy facade** over `RenderSceneStorage`, kept for focused
> runtime tests and older internal paths. New frame/extraction contracts use
> `RenderSceneSnapshot`, `RenderSceneStorage`, `RenderExtractionView`,
> `RenderFrameDataView`, or `RenderQueue` directly.

This is exactly the kind of boundary a renderer needs. It keeps rendering deterministic,
inspectable and easier to evolve.

---

## Frame Data Flow

The next diagram shows how live scene state turns into a rendered frame.

```text
ecs::World / Scene
  -> RenderSceneSnapshot
      -> ECSExtractor
          -> RenderSceneStorage
              -> RenderQueue
                  -> RenderGraph (FrameGraphStage)
                      -> FrameExecutionStage
                          -> IDevice / ICommandList / ISwapchain
                              -> Final Image
```

The mental model is simple:

1. scene state lives in the ECS
2. extraction builds stable frame-local data
3. render preparation builds queues and frame inputs
4. graph compilation defines executable frame order
5. the backend executes and presents the final image

---

## Render Representation

The extracted render state is built from lightweight render-facing proxy structures.

### RenderProxy

```cpp
struct RenderProxy
{
    EntityID       entity;
    MeshHandle     mesh;
    MaterialHandle material;
    math::Mat4     worldMatrix;
    math::Mat4     worldMatrixInvT;
    math::Vec3     boundsCenter;
    math::Vec3     boundsExtents;
    float          boundsRadius = 1.f;
    uint32_t       submeshIndex = 0u;
    uint32_t       layerMask    = 0xFFFFFFFFu;
    bool           castShadows  = true;
    bool           visible      = true;
    BufferHandle   boneBuffer;   // invalid if not skinned
};
```

`RenderProxy` is intentionally flat and render-oriented. It lets the renderer operate on
stable frame data instead of live scene component state.

### Lights and other feature data

There is **no** global `LightProxy` list on the render world. Per-feature frame data —
lights included — is written into the frame's feature-data registry during extraction
and read back by name/type. For example, the lighting AddOn extracts `LightComponent`s
into its own `LightingFrameData` (`addons/lighting/LightingFrameData.hpp`), retrieved
through `GetFeatureData<…>()` / `GetOrCreateFeatureData<…>(name)`. This keeps optional
rendering features (lighting, shadows, GTAO, …) decoupled from the core proxy structure.

---

## Queue-Oriented Render Preparation

After extraction, visible render work is organized through `RenderQueue`, `DrawList` and
`DrawItem`.

```cpp
struct DrawItem
{
    SortKey        sortKey;
    MeshHandle     mesh;
    MaterialHandle material;
    EntityID       entity;
    uint32_t       layerMask = 0xFFFFFFFFu;

    BufferHandle gpuVertexBuffer;
    BufferHandle gpuIndexBuffer;
    BufferHandle boneBuffer;          // invalid if not skinned
    uint32_t     gpuIndexCount   = 0u;
    uint32_t     gpuVertexStride = 0u;
    uint32_t     submeshIndex    = 0u;

    uint32_t cbOffset = 0u, cbSize = 0u;
    uint32_t instanceDrawOffset = 0u;
    uint32_t instanceCount = 1u, firstInstance = 0u;

    math::Vec3 boundsCenter{}, boundsExtents{};
    bool       hasBounds = false;

    bool hasGpuData() const noexcept;
    bool operator<(const DrawItem& o) const noexcept; // by sortKey
};

struct DrawList
{
    RenderPassID          passId = StandardRenderPasses::Opaque();
    std::vector<DrawItem> items;
    bool                  sorted = false;
    void Add(DrawItem&& item);
    void Sort();
};

struct RenderQueue
{
    std::vector<DrawList>                    lists;
    std::unordered_map<RenderPassID, size_t> indices;
    std::vector<PerObjectConstants>          objectConstants;
    std::vector<PerObjectConstants>          instanceObjectConstants; // instanced draws
    std::vector<EntityID>                    instanceEntities;
    uint32_t                                 activeShadowResolution = 0u;

    DrawList& GetOrCreateList(RenderPassID passId) noexcept;
    DrawList* FindList(RenderPassID passId) noexcept;
    void      SortAll();
};
```

That means the CPU-side renderer is queue-oriented rather than immediate-command
oriented — and the queue is keyed by **render pass id**, not a fixed set of categories.
Draw lists are created on demand per pass (opaque, shadow, transparent, UI, …) via
`GetOrCreateList(passId)`, which lets features contribute their own passes without
modifying a hard-coded queue layout.

Per-object data goes to the GPU as `PerObjectConstants` (world matrix, inverse transpose,
entity id). On Vulkan the same data is sent as push constants
(`VulkanPerObjectPushConstants`, 112 bytes).

The engine first decides what should be rendered in each pass, and only later turns that
prepared work into backend submission. This keeps frame preparation understandable and
keeps execution logic separate from scene analysis.

---

## Frame Stages

The frame pipeline is split into dedicated stage classes, run in order by the
orchestrator:

- `FrameExtractionStage` — reads world-facing scene state and builds extracted frame data
- `FrameConstantStage` — builds frame-level constants (camera/view/lighting globals)
- `FrameShaderStage` — collects and commits required shader variants
- `FrameUploadStage` — collects and commits GPU uploads (geometry, constants)
- `FrameGraphStage` — builds the executable render graph from prepared frame state; the
  compiled graph is cached per view and rebuilt only when its inputs change
- `FrameExecutionStage` — submits the graph through the backend and presents

(Material collection/commit and queue building happen within this sequence; see the
`RenderFrameExecutionState` step list above. There is no single monolithic
"preparation" class — preparation is the constant/shader/upload trio.)

This staged model is one of the clearest signs that the engine is built with structure
rather than with one large mixed render path.

---

## Feature-Oriented Rendering

KROM uses a `FeatureRegistry` to extend renderer behavior through features instead of
hardwiring everything into one fixed path. Features implement `IEngineFeature`
(an alias of `IRenderFeature`: `GetName`, `GetID`, `GetDependencies`, `Register`,
`Initialize`, `Shutdown`) and are initialized/shut down with the renderer.

In `Register(FeatureRegistrationContext&)` a feature contributes renderer hooks:

- scene extraction steps (`RegisterSceneExtractionStep`) — write proxies and
  per-feature frame data
- frame constants contributors (`RegisterFrameConstantsContributor`)
- render pipelines (`RegisterRenderPipeline`, optionally as default)
- pass contributors (`RegisterPassContributor`)
- frame parameter blocks (`RegisterFrameParameterBlock`, see below)

Features do **not** register ECS components; component metas are registered separately
in the `ecs::ComponentMetaRegistry` the world is built from.

The editor and runtime use `src/app/StandardRenderFeatures.hpp` to compose the
stock Forward / Forward+ renderer. The host owns shared resources, project settings
and editor overlays. Features declare required IDs with `GetDependencies()`.
`GetOptionalDependencies()` orders a feature after a provider only when that
provider is present. The registry rejects missing required providers and cycles
before startup. Shutdown runs in reverse order.

### Replacing a render pipeline

A host can register its own `IRenderPipeline` through a feature and mark it as
the default. For several registered pipelines, call
`system.GetFeatureRegistry().SetActiveRenderPipeline(name)` after initialization
and before rendering. Selection requires a unique name. Failed selection leaves
the current pipeline active. `PipelineCapabilities` describes scene color, depth
prepass and extra color targets. The frame graph filters pass contributors
according to their required inputs. A replacement must publish the resources
it advertises using the names in `renderer/StandardFrameResources.hpp`.

`renderer/SceneBindings.hpp` and `renderer/SceneLightingBindings.hpp` carry
per-view resources to the scene pass. Producers claim fixed shader registers
with `RegisterSceneBinding`. The registry checks ownership, range, descriptor
type and stage support. This preserves the existing shader register layout.
The shadow add-on owns per-view shader variant selection and warmup filtering.
A shader runtime accepts one variant contributor at a time.

### Add-on parameter blocks in the frame constants

An AddOn that needs a few per-frame values in its shaders does not add named fields to
`FrameConstants`. The core reserves a generic area at the end of the PerFrame buffer
(`b0`): `featureParams`, `kFrameParameterSlotCount` (24) slots of 16 bytes, starting at
offset 2320 (`packoffset(c145)`). The core only zeroes it each frame.

- **Claim:** in `Register`, the feature calls
  `FeatureRegistrationContext::RegisterFrameParameterBlock({name, firstSlot, slotCount})`.
  The registry rejects a range outside the area or one that overlaps a block of another
  feature; like other registration errors, this fails `InitializeAll` with a log line.
- **Fill:** the feature's `IFrameConstantsContributor` writes its own trivially copyable
  struct with `WriteFrameParameterBlock(fc, block, value)`, which refuses data larger
  than the claimed slots.
- **Bind:** nothing extra; the block travels in `b0`, so DX11 and Vulkan bind it
  the same way as the rest of the frame constants.
- Shaders that need the full parameter area declare `float4 featureParams[24]` or an
  equivalent layout. The contact trace uses nine slots followed by five typed local
  lights. Shaders that use only the original nine slots keep their existing offsets.
- **Slots in use:** 0 GTAO (`kGtaoFrameParameterBlock` in `addons/gtao/GtaoPass.hpp`:
  radius, bias, intensity, enabled), 1 probes, 2 forward shading (BRDF options), 3–4
  contact shadows, 5–6 shadow filter (PCSS light sizes), 7 SSR, 8 surface cache and
  9–23 local contact shadows (position and range, spot direction and cone, light
  index and fade weight per light).
- The parameter area holds 384 bytes. Larger data (for example per-probe arrays) belongs in a
  buffer of its own. GTAO's debug bits `DBG_VIEW_GTAO`/`DBG_DISABLE_GTAO` are still core
  `DebugFlags`; moving them needs a registration for debug views, not this mechanism.

---

### GI providers

A desktop GI add-on implements `surface_cache::ISurfaceCacheGather` and declares
a dependency on `krom-surface-cache`. In `Initialize`, call
`cache->RegisterGather(id, provider)` with a stable project ID. Check the return
value. In `Shutdown`, call `cache->UnregisterGather(id, *provider)` before
dropping the provider. Registration and selection happen between frames.

The host passes the saved ID to `RequestGather`. The ID survives a project
round trip even if the add-on is unavailable. The default provider is Radiance
Cascades. Without a registered default, the surface cache uses its built-in
`screen_probes`. An inactive provider also uses that internal path until ready.
Use `SelectedGatherId()` to gate provider work and release private histories
when deselected. The cache resets its own view and world histories on a switch.
The editor obtains the available choices from `GatherIds()`.

### Diagnostic shader variants

Rendering add-ons declare their opt-in names. The desktop host reads them during
feature setup and configures `ShaderCompiler::SetSourceDefines` per target.
Include expansion precedes variant selection so a shared tracing include also
affects reflection and forward shaders. Both cache keys use the resulting
defines. Restart the host after changing the environment.

## AddOn Map

Every AddOn lives in `addons/<name>/` with its own `CMakeLists.txt` and static library.
AddOns link against `engine_core` and the core layers; links between AddOns are kept to
genuine dependencies.

| AddOn | Library | Kind | Notes |
| --- | --- | --- | --- |
| `dx11`, `vulkan`, `null` | `engine_<name>` | backend | self-registering device backends |
| `forward` | `engine_forward` | render feature | forward / Forward+ pipeline, sky, bloom, auto exposure, tonemap, post-AA |
| `mesh_renderer` | `engine_mesh_renderer` | render feature | `MeshComponent`/`MaterialComponent`, extraction, mesh collision queries |
| `lighting` | `engine_lighting` | render feature | `LightComponent` extraction |
| `scene_bvh` | `engine_scene_bvh` | render feature | shared ray queries |
| `hiz` | `engine_hiz` | render feature | depth pyramid and occlusion |
| `shadow` | `engine_shadow` | render feature | cached shadow maps / CSM |
| `gtao` | `engine_gtao` | render feature | ambient occlusion (ambient term only) |
| `contact_shadow` | `engine_contact_shadow` | render feature | screen-space contact shadows |
| `ssr` | `engine_ssr` | render feature | screen-space reflections |
| `probes` | `engine_probes` | render feature | local reflection probes |
| `surface_cache` | `engine_surface_cache` | render feature | global illumination (surface cache, screen probes) |
| `radiance_cascades` | `engine_radiance_cascades` | render feature | off by default: gathers the GI with split radiance cascades (probes on the visible surfaces); needs `surface_cache` |
| `outline` | `engine_outline` | render feature | editor selection outline |
| `unlit`, `lit`, `pbr` | `engine_<name>` | materials | material models and instance builders |
| `camera` | `engine_camera` | library | `CameraComponent`, builds the `RenderView` |
| `debug_draw` | `engine_debug_draw` | library | immediate debug lines |
| `text` | `engine_text` | library | screen text |
| `postprocess` | `engine_postprocess` | library | post-process volumes, blended per frame by the hosts |
| `particles` | `engine_particles_data` + `engine_particles` | library | particle emitters and simulation |
| `ui` | `engine_ui_data` + `engine_ui` | library | game UI layouts (`*.kui`): anchors, sizes, text, gradients, pictures, bars, buttons; menu input (`UiMenuControl`); drawn after post-AA (`frame.game_ui`) |
| `animation` | `engine_animation` | gameplay system | node/skeletal animation, skinning upload |
| `script` | `engine_script` | gameplay system | C++ scripts, gameplay API, triggers |
| `physics` | `engine_physics_data` + `engine_physics` | gameplay system | rigid bodies and colliders (Jolt), see below |
| `audio` | `engine_audio_data` + `engine_audio` | gameplay system | audio sources/listener (miniaudio) |
| `gameplay` | `engine_gameplay` | gameplay system | `GameSimulation`: the shared game loop of runtime and editor *Play* |
| `prefab` | `engine_prefab` | data | prefab recipes; uses mesh_renderer, animation, script, physics data |
| `gltf` | `engine_gltf` | importer | glTF import into the asset pipeline |
| `editor` | `engine_editor` | render feature + tools | in-app ImGui editor |
| `mcp` | `engine_mcp` | tools | MCP server: external AI clients control the editor |
| `ai_agent` | `engine_ai_agent` | tools | HTTP client for the editor's AI assistant |

---

### Building a reduced runtime

Set `KROM_BUILD_EDITOR=OFF` for a runtime without the stock editor. Each
switch below uses the `KROM_WITH_` prefix. Defaults are enabled at build time.
Runtime scene settings can only activate features present in the build.

| Switch suffix | Effect when disabled |
| --- | --- |
| `SCENE_BVH` | Disables `SURFACE_CACHE` and its dependent `RADIANCE_CASCADES`. Shadow maps and screen-space contact shadows can still run. |
| `SURFACE_CACHE` | Omits GI and disables `RADIANCE_CASCADES`. |
| `RADIANCE_CASCADES` | Keeps the base surface cache available. |
| `HIZ` | Disables `MESHLET_CULLING`. SSR can use linear tracing. Forward and SSR share the remaining `engine_hiz_core` helpers. |
| `MESHLET_CULLING` | Omits the meshlet culling implementation. |
| `SHADOWS`, `CONTACT_SHADOWS`, `GTAO`, `SSR`, `PROBES` | Omit the respective rendering feature. Probe scene data remains readable. |
| `PARTICLES`, `UI` | Omit rendering while retaining simulation and layout data respectively. |
| `PHYSICS`, `AUDIO` | Skip the service implementation and its external dependency. |

The full editor uses UI, particles, shadows, contact shadows, probes, Hi-Z,
surface cache and radiance cascades for tools and previews. CMake diagnoses
missing prerequisites during configuration. The SDK build signature includes
the feature switches.

`KROM_MINIMAL=ON` selects a separate core and Null test profile without the
stock pipeline or SDK. Build `krom_addon_tests` and run CTest to check registry
contracts, an independent render graph and include boundaries. For regular
builds also build `krom_tests` for the enabled suites. CMake checks target
links and cycles during configuration. See `.github/workflows/build.yml`
for complete profiles.

---

## Gameplay Systems

Rendering features plug into the `FeatureRegistry`. Gameplay systems do not render
anything, so they follow a simpler pattern modelled on `addons/animation`: the AddOn
owns its components plus a system object. `GameSimulation` (`addons/gameplay`) calls
these systems once per frame in a fixed order; the `krom.h` runtime and *Play* in the
editor both use it, so a game behaves the same in both.

### Frame order (`GameSimulation::RunFrame`)

```text
BeginFrame:  delta = frame delta * time scale (Time, FrameCount for scripts)
game UI:     open menu gets mouse, keys and gamepad (button events → OnEvent of this frame);
             the game sees no input while a menu is open
host hook:   beforeScripts (runtime: tick callback, user systems)
scripts:     ScriptList::Update  (OnStart / OnUpdate)
             script events       (OnEvent; events raised here arrive next frame)
             ScriptTriggerSystem (OnTriggerEnter / OnTriggerExit)
             collision events of the previous physics step (OnCollisionEnter / OnCollisionExit)
deferred:    Destroy() requests, LoadScene() request, QuitGame()
fixed:       PhysicsWorld::Sync
             per due fixed step (FixedTimestep, 1/60 s, at most 4 per frame):
               WriteBack (true pose) → ScriptList::FixedUpdate (OnFixedUpdate) → Sync → StepFixed
             PhysicsWorld::WriteBack(alpha)  (interpolated pose for display)
deferred:    Destroy() / LoadScene() from OnFixedUpdate
animation:   AnimationSystem (optional), skinning upload
late:        OnLateUpdate (e.g. cameras follow the pose of this frame)
host hook:   beforeTransforms (local bounds, editor sync)
             TransformSystem, BoundsSystem
UpdateLate:  audio (listener, sources at the current pose), particles
render (extraction → frame graph → backend), outside GameSimulation
```

Scripts run first so that their transform changes and physics commands are visible to
the physics step of the same frame. Structural changes requested by scripts (destroying
entities, switching scenes) are deferred until all scripts have run. Physics writes its
results into `TransformComponent` before the `TransformSystem` propagates world
transforms, so rendering always sees the simulated pose of the current frame — with
interpolation (default) blended between the last two fixed steps.

All gameplay time is scaled by the time scale (`SetTimeScale`, `ctx.SetTimeScale`): at 0
`OnUpdate` keeps running with a delta of 0 (so a pause menu can react), while fixed
steps, physics and animation stand still.

### Scripts (`addons/script`)

Scripts are C++ classes derived from `script::ComponentScript`. A `ScriptList`
component holds the script instances of an entity. Every callback receives an
`IScriptContext`, which is the gameplay API: component access, transform helpers,
input, raycasts/overlaps, prefab instantiation, deferred destroy, scene loading, and
physics commands. Runtime services reach the context through `ScriptServices`; every
service is optional, and without it the helpers return neutral values. This keeps
scripts testable without a running engine.

Project scripts are discovered by the editor from their declarations (a class deriving
from `ComponentScript`, its public variables as fields; `KROM_HIDE` hides a variable,
`KROM_PREFAB` marks a prefab field) and registered via the generated
`KromRegisterGameScripts()` function. The editor loads them as a script module for
*Play*; the runtime links them.

### Physics (`addons/physics`)

The physics AddOn wraps [Jolt Physics](https://github.com/jrouwe/JoltPhysics) and keeps
it out of every public header. It is split into two libraries:

- `engine_physics_data` — components and serialization, no Jolt. The editor, prefabs and
  the scene loader only need this part.
- `engine_physics` — `PhysicsWorld`, the simulation. Jolt is linked `PRIVATE`.

Jolt is fetched by CMake (`FetchContent`) on the first configure. With
`KROM_WITH_PHYSICS=OFF` the simulation is not built; scenes and prefabs that contain
physics components still load.

Body model:

- A `RigidBodyComponent` turns an entity **and its hierarchy** into one body. All
  colliders on that entity and on its children (without their own rigid body) are merged
  into a single compound shape; only the rigid-body entity's transform is driven by
  physics.
- Colliders without a rigid body anywhere in their hierarchy become static obstacles.
- Colliders are the core `ColliderComponent`: a list of any number of shapes (box,
  sphere, capsule), each with its own offset and orientation. Triggers stay an
  `OBBComponent` with `isTrigger = true`. Older scenes with single box/sphere/capsule
  colliders are converted when the scene is loaded.
- Body types: static, dynamic, kinematic. Kinematic bodies follow their transform;
  dynamic bodies are teleported when a script or the editor sets their transform.

`PhysicsWorld::Sync` mirrors the ECS into Jolt (create/remove/rebuild bodies, kinematic
targets, teleports), `Step` advances in fixed steps (default 1/60 s, at most 4 per frame),
and `WriteBack` writes dynamic bodies back. Contacts are collected through Jolt's
contact listener and reduced to one enter/exit event per body pair; contacts of sleeping
bodies are kept, so resting objects do not produce spurious exit events.

Scripts reach physics through `script::IPhysicsService`, an interface owned by the script
AddOn. The runtime provides an adapter onto `PhysicsWorld`, so `engine_script` never
depends on `engine_physics`.

---

## Scenes, Prefabs and Projects

**Scenes.** A scene file (`.json` in the editor, `.kscene` for the runtime) is the output
of `serialization::SceneSerializer`. Each component type has a serializer handler; AddOns
register their own handlers (`Register<AddOn>SerializationHandlers` /
`Register<AddOn>DeserializationHandlers`), so the core serializer never needs to know
AddOn component types. `.kscene` is the same format without editor-only components.

**Prefabs.** `addons/prefab` stores entity hierarchies as recipes
(`PrefabEntityRecord`): transform, mesh/material references, collision, animation,
scripts and physics components. `BuildPrefabFromWorldEntity` captures a hierarchy,
`InstantiatePrefab` recreates it.

**Projects.** A game project is a folder under `projects/` with a `krom-project.json`
(name, runtime target, backend, asset root, scene order). CMake globs these files and
creates one runtime executable per project and backend
(`krom_runtime_<runtimeTarget>_<backend>`), linking the project's scripts. *Play* runs
the game inside the editor (`GameSimulation`); *Export* builds that executable and copies
it together with the content.

*Export* always ships a release runtime: a Debug editor builds it in the sibling
`x64-Release` directory, configuring it with CMake first if it does not exist yet. Outside
Debug the runtime has no console window and the MSVC runtime DLLs are copied next to it,
so the exported folder (`<Project>/Build/<config>-<backend>/`) runs without an installed
Visual C++ Redistributable.

Shaders are precompiled during export, as in other engines: the exported runtime is started
once with `--warmup-shaders`, hidden and without an audio device, renders every scene of the
scene order for a few frames and quits. This fills `shader-bin/` (and the IBL cache) in the
export folder, so the player's PC only loads artifacts and needs no `dxc.exe` from the Vulkan
SDK. Shader cache keys hash paths relative to the engine asset folder or the folder holding the
cache, so the cache stays valid when the game folder is moved. Editor and runtimes have no console window:
the log goes to `logs/<exe name>.log` next to the executable (`core/LogFile.hpp`, previous run
kept as `.previous.log`); the export reports errors from the warm-up run.

---

## Editor

The editor (`addons/editor`) is an AddOn that draws an ImGui UI (docking, multiple OS
windows) on top of the rendered frame. The main UI code is split by area:

- `EditorUI.cpp` — entry points (`DrawEditorPanels`, `DrawLightDebugLines`), layout,
  transform math, viewport picking, editor camera
- `EditorUIHierarchy.cpp` — hierarchy panel
- `EditorUIInspector.cpp` — component sections and environment
- `EditorUIProject.cpp` — start screen, dialogs, menu bar, project settings, prefab
  save/spawn
- `EditorUIViewport.cpp` — gizmos, snapping, OBB handles, collider wireframes

Further windows have files of their own, for example the material graph
(`EditorMaterialGraph.cpp`), the animation window and controller graph, the asset
browser, the prefab window, the profiler and the AI assistant.

Helpers shared between these files live in `namespace editor::detail` and are declared
in `EditorUIInternal.hpp`; everything else stays file-local. Scene edits go through
`EditorCommands`, which provides undo/redo via scene snapshots.

*Play* simulates the game inside the editor with the same `GameSimulation` as the
runtime; the project scripts come from the loaded script module.

---

## Backend Abstraction

Backend execution is isolated behind interfaces such as `IDevice`, `ISwapchain`,
`ICommandList` and `IFence`.

```cpp
class IDevice
{
public:
    virtual bool Initialize(const DeviceDesc& desc) = 0;
    virtual void Shutdown() = 0;
    virtual void WaitIdle() = 0;

    virtual std::unique_ptr<ISwapchain> CreateSwapchain(const SwapchainDesc& desc) = 0;

    virtual BufferHandle       CreateBuffer(const BufferDesc& desc) = 0;
    virtual TextureHandle      CreateTexture(const TextureDesc& desc) = 0;
    virtual RenderTargetHandle CreateRenderTarget(const RenderTargetDesc& desc) = 0;

    virtual ShaderHandle   CreateShaderFromSource(...) = 0;
    virtual ShaderHandle   CreateShaderFromBytecode(...) = 0;
    virtual PipelineHandle CreatePipeline(const PipelineDesc& desc) = 0;

    virtual std::unique_ptr<ICommandList> CreateCommandList(QueueType queue = QueueType::Graphics) = 0;
    virtual std::unique_ptr<IFence>       CreateFence(uint64_t initialValue = 0u) = 0;

    virtual void BeginFrame() = 0;
    virtual void EndFrame() = 0;
};
```

Backends are registered as factories and selected by
`DeviceFactory::BackendType { Null, DirectX11, DirectX12, Vulkan }`. Registered
backends are `Null`, `DirectX11` and `Vulkan`; `DirectX12` is only reserved in the
enum. This boundary is critical:

- the renderer decides what work needs to happen
- the backend decides how that prepared work is executed

That split prevents API-specific execution details from leaking upward into high-level
frame preparation code.

---

## Resource Runtime Layer

KROM separates renderer structure from GPU resource lifecycle through dedicated runtime
systems such as:

- `GpuResourceRuntime`
- `ShaderRuntime`
- `MaterialSystem`
- `EnvironmentSystem` (IBL)
- `PipelineCache`

That matters because shader management, GPU uploads, material preparation, environment
lighting and pipeline reuse are handled by dedicated subsystems instead of being
scattered across the renderer.

This leads to a cleaner internal structure:

- `MaterialSystem` owns material-side state
- `ShaderRuntime` resolves shader-related runtime work (variants, environment state)
- `GpuResourceRuntime` realizes GPU resources
- `EnvironmentSystem` owns IBL environments
- `PipelineCache` avoids redundant pipeline creation

That separation makes the renderer easier to maintain as the engine grows.

---

## Render Graph Layer

KROM includes a dedicated render graph layer under `rendergraph/`.

Key parts include:

- `RenderGraph` — passes, resources, and their dependencies
- `CompiledFrame` — the validated, executable result of compiling the graph
- `ResourceAliaser` — transient-resource lifetime/aliasing analysis

The pipeline that *populates* the graph is feature-driven: the active render pipeline
(registered by the forward AddOn; its recipe is built by `StandardFrameRecipeBuilder` in
`addons/forward/StandardFramePipeline.hpp`) builds the graph from a frame recipe and the
registered pass contributors.

This means the engine does not stop at queue building. It also compiles prepared work
into a validated execution structure that reasons about:

- pass order
- resource usage and aliasing
- frame compilation
- executable frame structure

This is the layer where prepared renderer data becomes actual frame execution logic.

---

## Parallelism Model

The engine has two CPU work systems.

### JobSystem

`jobs::JobSystem` provides worker-thread based execution for local data-parallel work
(e.g. parallel extraction and draw-list building).

The pool is a core service without any tie to rendering. It belongs to the engine
host, not to the renderer: the `krom.h` runtime and the editor each own one pool,
start it before its first user and stop it after the last one. The renderer gets it
through `RenderSystem::SetJobSystem()` before `Initialize()` and passes it on to the
frame stages and the `EnvironmentSystem`; without a pool it runs its jobs on the
calling thread. Game code reaches the pool with `Krom::GetJobSystem()`, scripts with
`IScriptContext::GetJobSystem()`, a program without a window simply creates a
`jobs::JobSystem` of its own. Worker jobs must not call the device: GPU objects are
created on the main thread.

### TaskGraph

`jobs::TaskGraph` provides explicit task dependency management for staged work.
`jobs::FrameScheduler` builds on it, but the engine's frame order does not use it: the
game loop order is fixed in `GameSimulation::RunFrame`, the render order in the
orchestrator.

The split keeps two things apart:

- coarse frame dependency structure
- local data-parallel work

This keeps the overall frame stable and understandable while still allowing heavy
workloads to scale across worker threads.

---

## Why the Architecture Works

The architecture holds together because every layer has a clear role.

- `PlatformRenderLoop` owns runtime and platform flow
- `ecs::World` owns authoritative scene state
- `Scene` provides higher-level scene convenience
- extraction converts scene state into render-facing frame data
  (`RenderSceneSnapshot` / `RenderSceneStorage`)
- `RenderQueue` organizes renderable work per render pass
- `RenderFrameOrchestrator` executes the frame pipeline in explicit, inspectable stages
- `rendergraph` compiles prepared work into an executable, validated frame structure
- backend interfaces isolate API-specific execution
- gameplay systems (scripts, physics, animation) run as AddOns in a fixed frame order
  (`GameSimulation`) before the scene is extracted, without touching the render path

That gives the engine a stable shape.

The important point is not just that the engine is modular. It is that the boundaries are
placed in the right places: runtime is separate from rendering, rendering is separate
from live scene state, feature behavior is separate from the core path, and backend
execution is separate from frame preparation.

That is why the architecture remains understandable and extensible even as the renderer
becomes more capable.
