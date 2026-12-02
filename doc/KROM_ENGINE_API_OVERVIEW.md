# KROM ENGINE API OVERVIEW

This document provides a high-level overview of how to use the KROM ENGINE API.

It focuses on the practical engine path, the main objects you interact with, and the minimal steps required to get a scene on screen.

This document is intentionally usage-oriented.
For architectural structure, see the Architecture document.
For exact types, methods, fields, and function behavior, see the API Reference.

> **Note on namespaces.** The code samples below assume `using namespace engine;` for
> readability. Fully qualified, the main objects live in `engine::renderer`
> (`PlatformRenderLoop`, `MaterialSystem`, `RenderView`), `engine::ecs` (`World`,
> `ComponentMetaRegistry`), `engine::platform` (`WindowDesc`, `StdTiming`, the platform
> classes), and `engine` (`Scene`).
>
> Component registration functions (`RegisterCoreComponents`,
> `RegisterMeshRendererComponents`, `RegisterCameraComponents`,
> `RegisterLightingComponents`) live directly in `engine`.
> Feature factories and AddOn helpers live under `engine::addons::*`
> (mesh renderer, lighting, shadow, camera view builder) and `engine::renderer::addons::*`
> (forward pipeline, GTAO, SSR, contact shadows).

---

## Practical Usage Flow

The following diagram shows the practical user-facing path from initialization to the per-frame loop.

```text
Register Components (ComponentMetaRegistry)
  -> Register Render Features / AddOns (RenderSystem)
      -> Initialize Platform
          -> Initialize PlatformRenderLoop
              -> Create ecs::World (with the registry)
                  -> Create Scene
                      -> Create MaterialSystem
                          -> Create Camera + Renderable Entities
                              -> Build a RenderView (by hand or via the camera AddOn)
                                  -> Update ECS State
                                      -> loop.Tick(world, materials, view, timing)
                                          -> Update ECS State
                                          -> loop.Tick(...)
```

The short version is:

1. register the component metas you will use
2. register the render features / AddOns you need
3. initialize the platform and the runtime loop
4. create the ECS world (passing the registry) and scene
5. set up materials, camera and renderable entities
6. produce a `RenderView` and call `Tick(...)` every frame

> **Why steps 1 and 2 come first.** KROM is AddOn-based. The renderer extracts and
> renders **only** what registered features and component metas describe. Skip them and
> `Tick(...)` runs successfully but produces an empty frame. Features must be registered
> before `Initialize`; registering one afterwards fails (see Section 11).

---

## 1. Purpose

This document answers one practical question:

**How do you use the engine to create a window, set up rendering, build a scene, and run frames?**

KROM can be approached in two ways:

1. **Direct engine path**
   - explicit setup of platform, window and renderer
   - explicit component and feature/AddOn registration
   - direct access to ECS world, scene data and rendering flow
   - intended for real engine usage, custom setup and advanced work

2. **Simplified entry path**
   - the `Krom::` wrapper (`include/krom.h`, implemented in `src/app/KromWrapper.cpp`)
     wraps common setup steps, including component and feature registration
     (`Krom::Graphics(...)` opens the window and sets up the full feature set)
   - reduces boilerplate
   - intended for quick demos and onboarding; the samples in `examples/` use it

This overview focuses on the **direct engine path**, because that is the path you use when working with the engine itself.

---

## 2. The Main Objects You Use

When using the engine directly, you mainly interact with a small set of runtime objects.

### `ecs::ComponentMetaRegistry`

This describes which component types exist and how they are reflected.

You use it to:

- register the core components (`RegisterCoreComponents`)
- register per-AddOn components (mesh renderer, camera, lighting, ...)
- hand the populated registry to the `ecs::World`

The world is constructed **from** a registry — it has no default constructor.

### Platform (`platform::IPlatform`)

This provides window creation, input and event pumping.

You create the platform for your OS (`platform::win32::Win32Platform` on Windows,
`platform::GLFWPlatform` where GLFW is used), call its `Initialize()`, and hand it to the
render loop. The render loop does **not** initialize the platform for you.

### `PlatformRenderLoop`

This is the outer runtime entry point.

You use it to:

- create the window and initialize device and renderer (`Initialize`)
- register render features / AddOns through its `RenderSystem`
- run one frame at a time (`Tick`)
- shut the runtime down cleanly

### `RenderSystem` (via `loop.GetRenderSystem()`)

This is where rendering features / AddOns are registered.

You use it to:

- register features such as the mesh renderer, lighting, shadows and a render pipeline
  (Forward or Forward+)
- read back per-frame statistics

### `ecs::World`

This is the core scene data container.

You use it to:

- create entities
- add components
- query scene data
- store the actual world state

### `Scene`

This is the higher-level scene helper built on top of the ECS world.

You use it to:

- create named entities
- build hierarchies
- manage parent-child relationships
- propagate transforms

### `MaterialSystem`

This manages material-side data used by rendering.

You use it to:

- create or register material state
- provide material data used by renderable entities

### `RenderView`

This is a plain value type describing the active view for one frame.

It carries view/projection matrices, camera position/forward, and per-view toggles
(shadows, bloom, ambient occlusion, background mode, layer masks).

You either:

- fill its matrices directly, or
- let the camera AddOn build it from a camera entity.

`RenderView` is **not** itself a camera entity — it is the per-frame snapshot the
renderer consumes.

### Timing (`platform::IPlatformTiming`)

`Tick(...)` takes a timing object that measures the frame delta. `platform::StdTiming`
is the standard implementation.

---

## 3. Basic Usage Flow

The direct usage flow is:

1. build a `ComponentMetaRegistry` and register the component metas
2. register render features / AddOns on the render system
3. create and initialize the platform, define the window description
4. initialize `PlatformRenderLoop`
5. create the `ecs::World` (passing the registry)
6. create scene entities (camera + renderables)
7. create or assign materials
8. produce a `RenderView`
9. call `Tick(...)` every frame
10. shut the runtime down when finished

That is the practical engine path.

---

## 4. Typical Startup Path

A typical startup sequence looks like this:

1. register components into a `ComponentMetaRegistry`
2. register render features / AddOns
3. initialize the platform and define a window description
4. initialize the runtime loop
5. create `ecs::World` from the registry
6. create `Scene`
7. create `MaterialSystem`
8. create camera and scene entities
9. build a `RenderView`
10. call `Tick(...)` every frame

In short:

- register components and features first
- initialize runtime second
- build scene third
- run frames last

---

## 5. Minimal Initialization Example

A minimal direct initialization flow looks like this (Windows):

```cpp
using namespace engine;

// 1. Component metas: the renderer only sees what is registered here.
ecs::ComponentMetaRegistry registry;
RegisterCoreComponents(registry);
RegisterMeshRendererComponents(registry);
RegisterCameraComponents(registry);
RegisterLightingComponents(registry);

// 2. Runtime loop + render features / AddOns (must happen before Initialize).
//    RegisterFeature returns false if the feature was rejected.
renderer::PlatformRenderLoop loop;
renderer::RenderSystem& rs = loop.GetRenderSystem();
if (!rs.RegisterFeature(addons::mesh_renderer::CreateMeshRendererFeature()) ||
    !rs.RegisterFeature(addons::lighting::CreateLightingFeature()) ||
    !rs.RegisterFeature(renderer::addons::forward::CreateForwardFeature()))
    return;

// 3. Platform, window and backend, then initialize.
platform::win32::Win32Platform platform;
if (!platform.Initialize())
    return;

platform::WindowDesc windowDesc{};
windowDesc.width  = 1280u;
windowDesc.height = 720u;
windowDesc.title  = "KROM";

const auto backend = renderer::DeviceFactory::BackendType::DirectX11;   // or Vulkan
if (!loop.Initialize(backend, platform, windowDesc))   // eventBus / deviceDesc optional
    return;

// 4. World (built from the registry) + scene-side systems.
ecs::World               world(registry);
Scene                    scene(world);
renderer::MaterialSystem materials;
platform::StdTiming      timing;

// 5. Per-frame view (filled by hand here; the camera AddOn can build it instead).
renderer::RenderView view{};
view.view           = /* world-to-view matrix */;
view.projection     = /* projection matrix */;
view.cameraPosition = { 0.f, 0.f, -5.f };
view.cameraForward  = { 0.f, 0.f,  1.f };

// Optional: game-side systems (animation, physics, AI) once per frame,
// after event pumping and before rendering. dt is in seconds.
loop.SetPreRenderCallback([&](float dt) { /* update ECS state */ });

while (!loop.ShouldExit())
{
    if (!loop.Tick(world, materials, view, timing))
        break;   // window closed or frame failed
}

loop.Shutdown();
platform.Shutdown();
```

This is the basic pattern you will follow in most applications using the direct path.

> The exact feature set you register depends on what you render. Forward+ is not a
> separate factory; it is a mode of the forward feature:
>
> ```cpp
> renderer::addons::forward::ForwardFeatureConfig cfg{};
> cfg.mode = renderer::addons::forward::ForwardRendererMode::ForwardPlus;
> rs.RegisterFeature(renderer::addons::forward::CreateForwardFeature(cfg));
> ```
>
> The same config also controls clear color, environment background and bloom
> (`enableBloom`, `bloomThreshold`, ...), plus shared tonemap, MSAA, post-AA and shading
> settings. Further AddOns are registered the same way, for example
> `addons::shadow::CreateShadowFeature(...)` for shadows and
> `renderer::addons::gtao::CreateGtaoFeature(...)` for ambient occlusion.
> The supported backends are DirectX 11 and Vulkan.

---

## 6. Creating Scene Content

Once the runtime is initialized, you create scene content through the ECS world and scene helpers.

Typical steps are:

1. create an entity
2. add transform data (`TransformComponent` + `WorldTransformComponent`)
3. add render-related components (`MeshComponent`, `MaterialComponent`, `BoundsComponent`)
4. assign mesh and material references (meshes/textures come from the asset pipeline)
5. ensure the object is visible to the active view

In practice, the renderer works from scene state. You do not submit loose draw calls manually. You create entities and resources, and the renderer builds the frame from that data.

The corresponding component metas must have been registered up front (see Section 5),
otherwise the components are invisible to extraction.

---

## 7. Creating a Camera

To render anything visible, you need a valid `RenderView` for the frame.

There are two ways to obtain it:

- **By hand:** fill `view.view`, `view.projection`, `view.cameraPosition`, and
  `view.cameraForward` yourself (as in Section 5).
- **Via the camera AddOn:** create a camera entity (transform + camera components),
  then let the camera view builder produce a `RenderView` from it each frame:

  ```cpp
  // Uses the primary camera entity in the world.
  if (!addons::camera::BuildPrimaryRenderView(world, width, height, view))
      { /* no usable camera */ }

  // Or a specific camera entity.
  if (!addons::camera::BuildRenderViewFromCamera(world, cameraEntity, width, height, view))
      { /* no usable camera */ }
  ```

  Both return `false` if no usable camera was found. An optional `CameraBuildOptions`
  argument sets the ambient color and intensity.

Either way, the `RenderView` is what `Tick(...)` consumes. If no valid view exists, the
renderer has no meaningful point of view and the scene will not render as expected.

---

## 8. Creating a Visible Object

A visible object is created through normal scene and resource setup.

Typical requirements are:

- a valid transform
- renderable state (mesh + material components)
- mesh reference
- material reference
- valid bounds for visibility processing

This is important:

A first visible object is **not** a special case in the API. It follows the same engine model as every other rendered object.

That means the normal workflow is:

1. create entity
2. add required components (whose metas were registered)
3. assign mesh/material data
4. run the frame

---

## 9. What Happens Per Frame

From the user side, one frame usually means one call to:

```cpp
loop.Tick(world, materials, view, timing);
```

That single call pumps window events, runs the pre-render callback, and drives the full
renderer frame for the current world state, using the features you registered before
`Initialize`.

`Tick(...)` returns `false` in two cases: the window was closed (then
`loop.ShouldExit()` is also `true`, and nothing is rendered in that call), or the frame
could not be rendered.

Game-side systems can either run before `Tick(...)` in your own loop, or be hooked in
via `loop.SetPreRenderCallback(...)`, which runs once per frame after event pumping and
before rendering.

From a practical usage perspective, the frame loop normally looks like this:

1. update your game or application state
2. write changes into ECS components
3. update camera/view state (matrices in the `RenderView`)
4. call `Tick(...)`
5. repeat

So the normal user-facing model is:

- update scene state
- let the renderer consume it
- render one frame

---

## 10. The Practical Mental Model

The simplest correct way to think about the engine is this:

- `ComponentMetaRegistry` declares which components exist
- registered **features / AddOns** declare what the renderer can do
- `ecs::World` stores the scene
- `Scene` helps build and organize that scene
- `MaterialSystem` provides material-side data
- `RenderView` defines how the scene should be viewed this frame
- `PlatformRenderLoop` renders the current frame

That is the core usage model.

You are not expected to build a frame manually. You register your components and
features, build scene state, and then run the renderer.

---

## 11. Minimal Requirements for Something Visible

To get a visible result on screen, you generally need **four** pieces:

### Registered components and features

The component metas and the render features / AddOns (mesh renderer, lighting, a render
pipeline) must be registered before initialization. Without them, frames run but render
nothing. Registering a feature after `Initialize` is rejected: `RegisterFeature` logs an
error and returns `false`.

Note: the `RenderView` toggles only switch features that are actually registered.
`RenderView::enableBloom` defaults to `true`, but bloom only appears if the forward
feature was also created with `ForwardFeatureConfig::enableBloom = true` (default
`false`). Likewise `enableShadows` and `enableAmbientOcclusion` default to `true`, but
need the shadow and GTAO features.

### A working runtime

The platform and the render loop must initialize successfully.

### A valid view

A `RenderView` with sensible view/projection matrices (filled by hand or built from a
camera entity).

### A renderable scene object

At least one entity must contain the data required to be treated as visible render
content (transform, mesh, material, bounds).

If any of those pieces is missing, you will usually get an empty frame.

---

## 12. First Visible Scene: Practical Path

A first visible scene usually follows this path:

1. register component metas
2. register render features / AddOns
3. initialize the platform and the runtime
4. create the ECS world from the registry
5. create the scene helper
6. create a camera (or build a `RenderView` by hand)
7. create one renderable object
8. assign its mesh and material
9. run the frame loop

That is the basic path from engine startup to first image.

---

## 13. Gameplay: Scripts, Physics and Projects

Rendering is only half of a game. The gameplay side is built from AddOns as well, and
in the usual workflow you do not wire it up yourself:

- **Projects.** A game is a folder under `projects/` with a `krom-project.json`. CMake
  creates one runtime executable per project and backend
  (`krom_runtime_<name>_<backend>`). The editor's *Play* builds and starts it.
- **Scripts.** Gameplay code is C++ classes derived from `script::ComponentScript`,
  attached to entities in the editor. Each callback receives an `IScriptContext` with the
  gameplay API (components, transforms, input, raycasts, spawning, scene loading,
  physics). See API Reference §15.
- **Physics.** Give an entity a Rigidbody and a collider (box, sphere, capsule) in the
  inspector; the runtime simulates it with Jolt Physics in fixed 1/60 s steps,
  interpolated for display. Scripts push bodies with `AddForce` / `AddImpulse` /
  `SetVelocity` (continuous forces in `OnFixedUpdate`) and react to `OnCollisionEnter` /
  `OnCollisionExit`. See API Reference §16.
- **Time.** `ctx.Time()`, `ctx.FrameCount()` and `ctx.SetTimeScale()` (0 = pause,
  0.5 = slow motion). See API Reference §15.
- **Scenes and prefabs** store all of this, including scripts with their field values and
  physics components. See API Reference §17.

Per frame, the runtime runs scripts first, then physics, then animation and transform
propagation, and finally renders the result (see *Gameplay Systems* in the architecture
document).

---
---


## 14. Summary

The practical usage path is:

1. register components (`ComponentMetaRegistry`)
2. register render features / AddOns (`loop.GetRenderSystem().RegisterFeature(...)`)
3. initialize the platform and `PlatformRenderLoop`
4. create `ecs::World` (from the registry)
5. create `Scene`
6. create `MaterialSystem`
7. build a `RenderView`
8. call `Tick(...)` every frame
9. shut down cleanly when done

The important point is simple:

**You use KROM by registering your components and features, building scene state, and running the frame loop.**

You do not work in an immediate-mode rendering style.
