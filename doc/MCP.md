# Editor MCP server

The editor can run a small [Model Context Protocol](https://modelcontextprotocol.io)
server so Claude Code (or any other MCP client on the same computer) can look
into the running editor: the open scene, the editor camera, the console, frame
timings and screenshots of the views. It is meant for debugging: the client sees
what you see without screenshots being passed around or the editor being
restarted.

Phase 1 tools only read. Phase 2 tools change only what the editor shows (the
editor camera, the debug view, live render options). Phase 3 tools change the
open scene, but only when the user allows it (**Allow Scene Changes**), and
each change is one undo step. No tool saves scenes or writes project files.

## Turning it on

1. Editor: **Editor Settings > External Tools > MCP Server (Claude Code)**,
   tick **Enable MCP Server**. The port defaults to 47811. The setting is
   stored per user (`editor-preferences.json`), not in the project.
2. Claude Code: the repository's `.mcp.json` points to
   `http://127.0.0.1:47811/mcp`. Approve the `krom-editor` server once when
   Claude Code asks. If you change the port, change it there too.

The server only listens on 127.0.0.1. Requests whose `Origin` header names
another host are refused. When two editors run with the server switched on,
only the first one gets the port; the second logs a warning.

## Background runs

Start the editor with `--hidden` for an off-screen 1920 × 1040 editor window.
The MCP server and its scene-edit permission follow the same preferences as
a visible session. Use `project_open`, `scene_open` and `play_start` to run a level.
Play saves the scene and may build scripts. Stop Play before closing.
Use the scene or game view for screenshots. A capture of the whole hidden
window can be black because the operating system does not display it.

## Tools

| Tool | Result |
|---|---|
| `fps_overlay` | Reads the FPS overlay settings. The overlay shows FPS, GPU time and smoothed editor CPU time (excluding backend frame begin and presentation) on separate lines. Optional `visible`, `candidates`, `meshlets`, `x` and `y` update them. Enabling `candidates` or `meshlets` also shows the overlay unless `visible` is explicitly false. This only requests statistics and leaves the rendering path unchanged. Both axes run from 0 to 1 within the available space in the scene or game view. |
| `editor_close_hidden` | Only offered by hidden editors. Closes the editor when Play is stopped and the scene is clean. |
| `editor_status` | Project, scene, backend, Debug/Release build, play state, view sizes, debug view flags, frame number, the project's scenes and whether the open scene has unsaved changes |
| `project_open` | Opens a project while none is open (`path`, default the last project) and waits until its start scene is loaded; refused while another project is open. Writes nothing |
| `scene_open` | Opens a scene by name (`editor_status` lists them) and waits until it is loaded. Only when the open scene has no unsaved changes; it is then left without saving. Camera moves are not changes |
| `scene_tree` | Entities in hierarchy order with stable editor id, name, parent, depth and component types; optional `filter`, `limit` |
| `entity_get` | All components of one entity (`id` or `name`) in the scene file format, plus world position and children |
| `selection_get` | Selected entities |
| `camera_get` | Editor camera (position, pitch/yaw, FOV, near/far, speed) |
| `gpu_draw_settings` | Set `path` to `auto`, `mesh`, `compute` or `direct` at runtime. Enable `occlusion` and `meshlets` for meshlet draws. `meshSupported` is the device capability. `meshShaderItems` and `computeItems` count planned jobs in the last view. `meshShaderDraws` and `meshPipelineFallbacks` are cumulative. `meshletIndexBytes` counts A/B buffers across views and frame slots, excluding retired buffers. The delayed `meshletsDrawn` count covers surviving opaque meshlets on both the task and compute paths. It excludes direct draws and depth passes. Diagnostic requests replay the task visibility test in compute. Counts may be unavailable while warming up or after a pipeline fallback. |
| `gpu_draw_settings` (LOD) | `lod` switches static geometry simplification on or off. `lodPixels` sets the projected error in pixels (0–4, default 0.75, 0 disables, overrides `lod`). Settings are live. `lod` reports the effective value including the project dialog preview. `projectAutomaticMeshLod` reports the saved value (default on). `render_settings_set` with `reset:true` restores the project settings. `lodMemory:true` counts all generated levels across loaded mesh assets. `lodCpuCapacityBytes` includes unused vector capacity. `lodIndexPayloadBytes` and `lodMeshletPayloadBytes` describe all levels before GPU allocation or alignment. `meshletIndexBytes` reports separate compute scratch buffers. |
| `frame_stats` (LOD) | In `counts`, `lodFullTriangles` and `lodTriangles` count opaque triangles before GPU visibility tests, weighted by instance count, for full and selected geometry. `lodReduced` counts reduced submesh instances. `lodInstanced` counts those included in multi-instance draws. |
| `gpu_timeline` | Vulkan with calibrated timestamps. Captures 2–30 consecutive frames (`frames`, default 6) with CPU events, queue submissions, GPU execution, passes and gaps over 0.5 ms on a shared clock. Enabling capture waits once for the GPU. |
| `screenshot` | PNG of a view (`view`): `scene`, `game`, `animation` (the animation window's preview) or `window` (the whole editor window with all panels, also when other windows cover it), scaled to `maxWidth` (default 1280). With `frames` > 1 the view is taken `frames` times, `intervalMs` apart, as one grid (`columns`) with the time of each image, to see motion. `cameraStep` (`position` [dx,dy,dz], `yawDeg`, `pitchDeg`) moves the editor camera after each image of the scene view, so the grid shows consecutive frames of a camera moving at a constant rate (use `intervalMs` 16 to take every rendered frame); the camera returns to its start afterwards. `entityStep` (`id`, `position` [dx,dy,dz]) moves an object the same way, for artefacts on moving objects without play mode; it needs *Allow Scene Changes* |
| `log_tail` | Latest console lines; `lines`, minimum `level`, `contains` |
| `frame_stats` | Measures `frames` frames (default 60): CPU frame time, CPU split into stages, slowest recorded passes, render counters (draws, shadow views/casters, proxies), GPU time per pass (steps inside a pass with `partOf`), `swapchain` (`mode` = VSync mode of the window: `vsync`, `smooth_vsync`, `unlimited`; `presentMode` = what the backend uses, e.g. `fifo_present_wait`; `images`; `refreshesPerFrame`), `transientTargets` (the render targets of the transient pool: `count`, `mb` and per size and format `groups` with `name` of the first user, `size`, `colorFormat`/`depthFormat` as enum values, `samples`, `count`, `mb`; the pool keeps up to one per frame in flight), `shadersCompiling` (material shader variants, the mask pass of ray-traced lights or its denoiser still compile in the background: wait before measuring), `shadowMask` (last scene view: `active` = the opaque pass reads the mask, `partial` = more lights overlap than it has channels (used only if every ray-traced light has one, otherwise `active` is false), `rayOnly` = no shadow atlas, `denoised` = soft ray-traced shadows go through the denoiser, `lights`/`rayLights`/`unmasked` = drawn shadow lights, of these ray-traced, of these without a channel), `rayAlpha` (alpha-tested `materials` in the scene BVH, opacity `layers` in use of `capacity`, `unsupported` materials that rays see as opaque, `animated` materials whose holes move, `baked` layers evaluated from a material graph, `baking` materials that still wait for one: wait before comparing shadows), `raySkinned` (skinned `instances`, their `triangles` and `bones` in the scene BVH, `runs` = frames so far that moved them on the GPU). `series` true adds every frame in order (`frameMs`, `acquireMs`, `presentMs`, `beginFrameMs`, `editorUiMs`, `recordMs`, `notMeasuredMs`, `stallMs`/`stalls` = CPU blocked on the GPU outside the frame pacing, reported one frame late, Vulkan only; `platformWindowsMs` for detached editor windows; `gpuFrameMs` = the GPU frame time frame pacing uses, Vulkan; `gpuSpanMs`/`gpuPassSumMs` = first pass begin to last pass end and the pass sum of the newest finished frame, unsmoothed; `refreshes` = refreshes per frame the frame pacer chose) to see the frame pacing. `gpuPasses` true (with `series`) adds `gpuPassMs`: every pass per frame, unsmoothed |
| `controller_get` | Read only: the controller open in the Controller window (`path` for another file, as saved): the working copy in the file format (with its layers), unsaved changes, selection, the layer whose graph is shown (`shownLayer`), the bones of the figure it plays on (`skeletonBones`, for layer masks) and the problems the editor shows |
| `controller_preview` | Controller preview of the animation window: `action` `start`/`stop`/`restart`/`pause`/`resume`/`status` (`pause` holds the time; values set while paused still show), `set` parameters and `layerWeights` (layer name -> 0..1) of the playing controller (preview copy, or in Play an object by `entity`/`name`; file and defaults stay untouched). Reports the state, its time, a cross-fade, parameter values, a blend space's clip shares (`kind` `blend1d`/`blend2d`; 2D also `at` = the point on the plane and each clip's `at` as `[x, y]`), the state's `syncGroup` and during a cross-fade `fadingOutNormalizedTime` and `synced` (true: a sync group keeps both states on one phase), per layer what it plays (`layers`: `blend` `replace`/`additive`, `weight` of the figure now, `fileWeight` of the controller, `showsOwnPose` false while its empty state lets the layers below through) and the last event |
| `controller_edit` | Phase 3: changes the open controller like the Controller window, one undo step each, unsaved until `save`: `open`, `show_layer` (id/name, `base`), `add_layer`, `set_layer` (`name`, `weight`, `blend` `replace`/`additive`, `mask` bone names), `add_state` (`clip`, none = empty state; `blendSpace` `true`/`"1d"` or `"2d"`; `syncGroup`), `set_state` (`state`, `syncGroup` name or `""` for none: looping states of one group cross-fade in step; `speed`), `set_blend_space` (`state`, `axes` 1/2 to switch between 1D and 2D, `param` or `paramX`/`paramY` by parameter name, `samples` `[{clip, at}]` with `at` a number (1D) or `[x, y]` (2D); replaces all clips of the blend space), `add_transition` (`from`/`to` names or ids, `conditions` with parameter names, `blend`, `exitTime`, `priority`), `add_parameter`, `set_entry`, `select`, `delete` (state, transition, parameter or layer), `replace` (whole `.animctrl` JSON text), `save`. State and transition actions work on the shown layer |
| `model_clips` | Clips of a model file (`model`, e.g. `Models/hero.glb`) with their `.clips` settings: id, name, source animation, loop, frame range, root motion, events, length and the `assetPath` (`<model>#clip/<id>`) for controllers. `action` `set` (Phase 3) changes one clip (`clip` id or name; `name`, `loop`, `startFrame`/`endFrame`, `rootMotion`), `replace` writes the whole `.clips` JSON; both write the file at once (no undo step) |
| `animation_pose` | Read only: an animated figure right now. `entity`/`name` = an object of the figure (default the selection); the animator with a controller on or above it is used. `preview` true reads the figure of the running controller preview instead (outside Play the scene object is not posed). `bones` (names) come back with the world position and rotation of their bone objects; `aimConstraints` lists every Aim Constraint of the figure with object, target, weight, `solved` (last frame, only in Play) and `residualDegrees`, the angle left between the object's axis and the target (near 0 = it points at the target); `twoBoneIk` lists every Two-Bone IK of the figure with object, target, pole, weight, `solved` (last frame, only in Play), `reached` and `distanceLeft`, the world distance between the object and the target after the solve (large when the target is out of the chain's reach or the weight is below 1), plus the joints `rootWorld`, `midWorld`, `tipWorld`; `footPlacement` lists the Foot Placement of the figure with object, `pelvisBone`, `weight`, `appliedWeight` (weight times its parameter times the fade in the air), `groundedBlend` (1 on the ground, 0 in the air), `solved` (the last frame changed the pose, only in Play), `pelvisOffset` (negative = lowered) and per foot `bone`, `traced`, `hit` (the ray found ground), `groundOffset` (ground under the foot against the ground under the figure), `offset` (the smoothed value in use), `reached`, `hitPoint`, `animatedWorld`, `targetWorld` and `footWorld` (the foot bone after the solve) |
| `retarget_get` | Read only: a retarget map (`*.retarget`), which lets a figure play clips made for another skeleton. `map` (path relative to Assets) and/or a figure (`entity`/`name`, default the selection; the animator on or above it, and its map when `map` is missing). Returns `source` (model), `hips`, the `bones` pairs `{source, target}`, `sourceBones` and `unpairedSourceBones`; with a figure also `targetBones`, `unpairedTargetBones` (they stay in rest pose), `problems` in words and, once its controller is bound (Play or controller preview), `convertedClips` |
| `retarget_edit` | Phase 3: changes a retarget map and writes the file at once (no undo step; figures using it convert their clips again). `map` = path relative to Assets. `create` (`source` model optional; fails if the file exists), `set_source` (`source`), `auto_map` (pairs the bones of the source model and of a figure by name and picks the hips; needs a figure: `entity`/`name`, default the selection), `set_bones` (`bones` `[{source, target}]`, an empty `source` removes the pair, `replace` true drops all other pairs), `set_hips` (`hips` = bone of the figure), `save`. Returns the map like `retarget_get`. The animator uses a map through its field `retargetMap` (set with `entity_set`) |
| `ui_get` | Read only: game UI layouts (`*.kui`). Without `path` the layouts of the open scene (objects with a `UiLayoutComponent`) and all layout files. With `path` the layout in the file format (`layout`), the rectangle every visible element gets on a screen of `width` x `height` pixels (default 1920 x 1080; `rect` `[x, y, width, height]` in canvas units, `pixels` on that screen, `path` names the element for `ui_edit`) and `problems`: text too small to read or cut off, elements outside the screen, buttons that overlap, missing fonts, characters or pictures |
| `ui_preview` | Read only: PNG of a game UI layout (`path`) on a screen of `width` x `height` pixels, drawn with the code the game uses over a plain `background` (gray, 0 to 1). `crop` `[x, y, width, height]` shows a part at full resolution; otherwise the image is scaled down to `maxWidth` |
| `ui_edit` | Phase 3: changes a game UI layout (`path`; `create` true makes the file) in the UI window like the user does: it opens in a tab, all `operations` of a call are one undo step, and with an error nothing is changed. `select` selects elements, `save` true writes the file (else the editor's auto save does). See "UI layouts" below. Returns the `created` paths, `unsavedChanges` and the `problems` on a screen of `width` x `height` |
| `ui_input` | Phase 3, only in Play (started by the user): uses the open menu of the running game like a player. `action`: `click` or `point` (`element` = path or name of a button or text field; a click into a text field only chooses it), `left`, `right`, `up`, `down`, `next`, `previous` (arrow keys and Tab), `confirm` (Enter, also in a text field), `cancel` (Escape), `type` (`text` goes into the chosen text field, filtered like typing: length limit, numbers only), `key` (`key`: `left`, `right`, `home`, `end`, `backspace`, `delete`, `selectAll`, `copy`, `cut`, `paste` in the chosen text field; `shift` extends the selection); without it only the state. Returns the event sent to the scripts and, two frames later, the open menu with its buttons, its text fields (content, a password as `(password)`; caret and selection in characters for the chosen one) and the chosen one. A hidden, disabled or covered button is an error |
| `particle_get` | Read only: particle effects (effect `.prefab` files). Without `path` the effect files in Assets and the effect shown in the particle window. With `path` the objects in list order (`index`, `id`, `name`, `parent`, `depth`, `root`, `selected`, `hiddenInPreview`, local `position`, `rotation` as quaternion `[x, y, z, w]`, `emitter` = the emitter values in the file format or null), `length` in seconds and `unsavedChanges`. An effect open in the window is read from there, with its unsaved changes |
| `particle_edit` | Phase 3: changes a particle effect (`path`) in the particle window like the user does: it opens in a tab, all `operations` of a call are one undo step, and with an error nothing is changed. `create` (a template) first writes a missing file, `save` true writes the file (else the editor's auto save does). See "Particle effects" below. Returns the objects, the `created` names and per object the `ignored` emitter fields that were not taken (out of range) |
| `particle_preview` | Opens a particle effect (an effect `.prefab`, `path` relative to Assets) in the particle window, or brings its tab to the front, and returns a PNG of the window's preview (`maxWidth`, default 960). With `time` (seconds) the playhead jumps there and the timeline pauses; the picture at a time is always the same (fixed seed and fixed step). Returns `time`, `length`, `playing`, `particles` (alive now), `objects` (the list of the window), `selected` and `unsavedChanges`. `create` (`empty`, `fire`, `smoke`, `sparks`, `explosion`, `rain`) first writes the file from that template when it does not exist (needs *Allow Scene Changes*); otherwise it changes no file |
| `camera_set` | Phase 2: moves the editor camera (`position`, `lookAt`, `pitchDeg`, `yawDeg`, `fovDeg`, ...); returns the camera before and after |
| `debug_view` | Reports or sets the debug view. Use `wireframe` for triangle edges on supported devices, `meshlets` for meshlet colours, or `none` for the regular view. Wireframe works independently of meshlet culling. |
| `gi_settings` | Phase 2: reports or sets the live surface cache GI options of the editor (not written to the project; its values are in Project settings > Rendering, `gi*` in krom-project.json, and return on project load, saving the project settings and play stop): `enabled`, `apply` (applied to the scene), `strength` (0..2), `gatherHistory` (frames a pixel of the final gather averages over, 4..63), `quality` (`high` = a screen probe per 16 pixels, `very_high` = per 8 pixels), `radianceCascades` (split radiance cascades instead of the final gather: probes on the visible surfaces), `cascadeSpacing` (metres between its finest probes, 0.25..1), `adaptiveHemisphere` (half of the cascades' rays go where the light comes from), `rayDivisor` (with it: 1 = all rays, 2 = half, 4 = a quarter), `fast` (fast mode: fewer rays, spread over two frames while something moves) and the GI debug `view` (`none`, `normal`, `distance`, `instance`, `nodes`, `cells`, `irradiance`, `samples`, `shaded_irradiance`, `shaded_indirect`, `shaded_coverage`, `shaded_specular`); `reset` true clears the radiance cache. Without arguments it only reports. Also returns `cells` (in use), `cellsActive` (registered last frame), `cellsRefused` (no free slot), `cellsCreated` and `cellsEvicted` (this frame), `chainBreaks` (new cells whose key was still stored further along the probing chain: an evicted slot before it cut the search short, the cell starts anew) and `cellCapacity` |
| `rc_probe_debug` | Diagnosis of the split radiance cascades, changes nothing: copies the probe buffers of the next traced frame of the scene view to the CPU and recomputes for a world `point` with surface `normal` the light the output pass gives it: level of detail, the 8 probes around it (rays this frame, known share, irradiance, weight, light of their own rays against that merged from coarser cascades, where their rays start), `binStats` (the fullest bins of the frame: most rays per cascade, the largest sum of light — its fixed point runs over at 65536 —, the most depths, and how often a sum ran over), per cascade above them their rays, passed share and light, and the probes of cascade 1 the merge reads. `dumpDir` (an existing folder) also writes the raw copy there (`state.bin`, `work.bin`, `merged.bin`, `irradiance.bin`, `meta.json`) for offline analysis |
| `render_settings_get` | Phase 2: live render options and the project's values |
| `render_settings_set` | Phase 2: changes live render options (shadow resolution/filter, GTAO, SSR, MSAA, ..., `shadowMask` for the shadow mask pass, `contactShadowMode` screen/hybrid/ray, `ssrTrace` linear/hiz/raytraced); `reset` brings back the project's values |
| `asset_list` | Phase 3, read only: models, prefabs, materials, scripts, scenes, textures, audio, UI layouts, fonts in `Assets` (`type`, `filter`) |
| `entity_create` | Phase 3: `kind` `asset` (model/prefab from `asset_list`, like a drop from the asset browser), `empty`, `light`, `camera`; optional `name`, `position`, `parent` |
| `entity_set` | Phase 3: changes fields of one component (`component`, `fields` as `entity_get` shows them), merged like an inspector edit; reports fields that were not taken |
| `entity_guid` | Phase 3: the GUID of an entity (`id` or `name`) for fields that refer to an object (script fields of type Entity, the `target` of an `AimConstraintComponent`, `target` and `pole` of a `TwoBoneIkComponent`); an entity without one gets it |
| `entity_set_parent` | Phase 3: moves an entity below another one (`parent` id or `parentName`; neither: it becomes a root), like a drag in the hierarchy; it keeps its place in the world. With the object of a bone as parent it is attached to that bone |
| `entity_delete` | Phase 3: deletes an entity with its children |
| `select` | Selects entities (`ids`); works without the scene switch |
| `component_add` | Phase 3: adds a component like the inspector's Add Component menu (fitted defaults; a rigidbody brings a box collider; `ColliderComponent` adds a shape, `colliderShape` box/sphere/capsule; `AimConstraintComponent` starts with the nearest bone above the object, set `target` (GUID of the target from `entity_guid`), `axis`, `bones`, limits and weight with `entity_set`; `TwoBoneIkComponent` goes on the object that shall reach the target (hand, foot or an object below it) and bends the two bones above it, set `target` and optionally `pole` (GUIDs from `entity_guid`), `midBone`/`rootBone` (empty = automatic), `matchRotation`, `weight` and `weightParameter` with `entity_set`; `FootPlacementComponent` goes on the figure (the object with the animator) and starts with pelvis and feet found by bone name, set `pelvisBone`, `feet` (list of `bone`, `midBone`, `rootBone`; empty joints = automatic), `traceUp`, `traceDown`, `maxPelvisOffset`, `maxFootTilt`, `footSpeed`, `pelvisSpeed`, `weight` and `weightParameter` with `entity_set`; it works in Play only) |
| `component_remove` | Phase 3: removes an addable component, a light, camera or the script list |
| `material_assign` | Phase 3: gives entities a `.mat` like a material drop (replaces their materials) |
| `script_api` | Read only: `ComponentScript.hpp` and `IScriptContext.hpp`, the C++ script API |
| `script_create` | Phase 3: new script (`className`, optional `folder` under `Assets/Scripts`) from the editor's template, like Create > Script |
| `script_attach` | Phase 3: attaches a script class to an entity, one undo step, also before it is built |
| `script_build` | Phase 3: builds and loads the script module (the first half of Play) and returns error lines on failure; never starts Play |
| `project_export` | Starts an export of the open project like File > Export (Release runtime, `Content/`, `shaders/`, DLLs, shader warm-up) to `<project>/Build/runtime-Release-<backend>/`; optional `backend` (`dx11`, `vulkan`) is stored as the project's backend first. Returns once started; `editor_status` then reports `export` (`running`, `ok`, `folder`, last message) |

Entity ids are the editor's stable ids. They stay the same while the editor
runs, including across undo/redo, but not across editor restarts.

## How it works

- `addons/mcp` (`engine_mcp`): HTTP on a background thread (Winsock on Windows, POSIX sockets on Linux; one short
  connection per request), JSON-RPC (`initialize`, `ping`, `tools/list`,
  `tools/call`), a queue for tool calls and a small PNG encoder. The transport
  is MCP "Streamable HTTP" with plain JSON responses; GET returns 405 because
  the server never pushes messages.
- `app/KromEditorAppMcp.cpp`: the tools. `KromEditorApp::UpdateMcpServer` runs
  once per frame before the frame is built, starts or stops the server from
  the preferences and pumps the queue. Tools therefore run on the main thread
  and read the views as rendered in the previous frame. While a scene loads,
  calls wait.
- A tool can span several frames (`frame_stats`): its handler returns false
  until it calls `McpCall::Finish`. A call that takes longer than 180 s returns
  an error to the client.
- `frame_stats` switches GPU pass timing on for its measurement (and skips the
  first 40 frames while the smoothed values settle) and releases it afterwards.
  `cpu.stagesMs` uses the same split as the editor profiler. `notMeasured` is
  the part of the frame no stage covers, mostly waiting (VSync, GPU). Entries
  with a dot (`opaque.draws`) and `buildGraph`, `uploads`, `parallelSection`
  are parts of the stages, not extra time.
- On Vulkan, `backend.beginFrame` includes `backend.acquire`. Use
  `gpu_timeline` to separate the slot wait (`beginFrame` to `slotWaited`),
  display wait (`presentWaitBegin` to `presentWaitEnd`) and Smooth VSync
  timer (until `pacingSleepEnd`). In Unlimited mailbox mode,
  `acquireDeferred` means no image was available immediately. Recording
  continues on a stand-in. The retry from `lateAcquire` to `acquired`
  counts toward `renderSubmit`. The final copy has its own command buffer
  in the timeline and falls outside the render pass timings. To check for
  overlap, compare the next frame's `recorded` time with the previous
  frame's last `gpuEnd`.
- GPU passes may report their own steps: an executor wraps a step in
  `RGExecContext::BeginGpuPart`/`EndGpuPart` (active only while GPU timing is
  on). They appear as `<pass>.<part>` with `partOf` in `frame_stats` and
  indented below their pass in the editor profiler; they are contained in the
  pass's time and not added to `totalMs`. `SurfaceCacheApply` (final gather)
  reports `Place`, `Generate`, `Trace`, `Composite`, `RayFilter`, `Integrate`,
  `Temporal`, `Filter` and `Output`.
- Phase 2 tools finish two frames after their change, so a following
  `screenshot` or `frame_stats` already sees it. The camera is not saved by
  itself, but saving the scene stores the editor camera as always. Live render
  options go back to the project's values with `render_settings_set`
  `reset`, when the project settings are saved or a project is loaded, and when
  play stops. Exposure and colour grading come from the scene and are not
  part of these tools.

## AI Assistant window

**View > AI Assistant** opens a dockable chat with Claude Code inside the
editor. The editor starts `claude.exe` (from PATH, `~/.local/bin`, the newest
copy bundled with the Claude desktop app, or the path under External Tools) in
the project folder:

    claude -p --input-format stream-json --output-format stream-json
           --include-partial-messages --verbose --restricted
           --tools Read,Glob,Grep,Edit,Write
           --strict-mcp-config --mcp-config <krom-editor on the current port>
           --allowedTools mcp__krom-editor --permission-mode acceptEdits
           --permission-prompts none --append-system-prompt <KROM context>

- `--restricted`: no shell or code-running tools; file tools only in the
  project folder. Anything that would ask for permission is refused.
- Only the `krom-editor` MCP server, so the assistant needs the MCP server on;
  the window offers to switch it on.
- One process per chat. Stop ends the process; the next message continues
  the same conversation with `--resume`. New Chat starts over.
- Login: the window checks `claude auth status --json` when it is first
  shown. When Claude Code is not logged in, **Log In to Claude** runs
  `claude auth login --claudeai`, which opens the sign-in page in the browser;
  the window polls the status until the sign-in is done.
- Code: `addons/editor/EditorAssistant.*` (chat state, stream-json parser),
  `addons/editor/EditorAssistantWindow.cpp` (window),
  `app/editor/AssistantProcess.*` (child process with pipes),
  `app/KromEditorAppAssistant.cpp` (glue).

## OpenAI-compatible backend (ChatGPT, Ollama, LM Studio)

**Editor Settings > External Tools > AI Assistant > Backend** switches the
window between Claude Code and any server with the OpenAI chat completions
API and tool calls: OpenAI (API key), Ollama (`http://localhost:11434/v1`),
LM Studio (`http://localhost:1234/v1`), llama.cpp and others. The model must
support tool calls; for models without image input turn off "Send
Screenshots as Images".

- Addon `addons/ai_agent` (`engine_ai_agent`), editor only like `engine_mcp`
  and left out of the SDK. It depends on `engine_core` only: no editor, no MCP.
  - `HttpClient`: blocking POST over WinHTTP with a cancel token.
  - `OpenAiAgent`: one user message on a worker thread: ask the model, run
    the tools it calls, send the results back, until it answers in text (at
    most 40 model calls). Tools come from a JSON-RPC callback (MCP `tools/list`
    and `tools/call`); the editor passes `McpServer::HandleMessage`, so the
    model gets exactly the same tools, run on the main thread. Three file
    tools of its own replace Claude Code's: `file_list`, `file_read` (project
    folder) and `file_write` (only below `Assets`).
  - Output is written as Claude Code stream-json lines, so the window's
    parser, tool lines and undo-per-answer work unchanged.
  - Screenshots go back as a user message with an image, since tool messages
    carry text only.
- The API key is stored in `editor-preferences.json` encrypted with DPAPI for
  this Windows user (`assistantApiKeyProtected`); without one, the
  `OPENAI_API_KEY` environment variable is used for api.openai.com.
- Stop cancels the running HTTP request and any waiting tool call
  (`HandleMessage` takes a cancel flag) and keeps the conversation; New Chat
  starts over. Changing the backend starts a new conversation.
- Local models are much weaker at long tool chains (reading, writing a
  script, building, fixing): fine for "make the light brighter", often not
  enough for a whole script without help.

## Scene changes (phase 3)

- Switch: **Editor Settings > External Tools > MCP Server > Allow Scene
  Changes** (`mcpAllowSceneEdits` in `editor-preferences.json`, off by
  default). Without it the tools answer with an error that says where to turn
  it on. During play they refuse, because Stop would throw the change away.
- `entity_create` with an asset uses `PlaceAssetInScene`, the same code as a
  drop from the asset browser. Empty objects, lights and cameras use the
  editor's create commands. A name or position given with it is applied as a
  second undo step.
- `entity_set` uses `SetEditorComponentFields`: the component's scene JSON is
  merged with the given fields and written back through its scene handler
  (`ApplyComponentRewrites`, shared with `RewriteEditorComponents`). The answer
  lists fields the component does not have or did not take.
- `entity_set_parent` uses `ReparentEntity`, the command behind a drag in the
  hierarchy panel. Imported figures bring one object per bone; in controller
  mode these follow the pose (`AnimationSystem`), so an object placed below a
  hand bone is carried by the hand.
- The scene becomes "modified" like after any edit; saving stays with the user.
- `component_add` uses `AddEditorComponent`, the same functions the inspector's
  Add Component menu calls (`EditorUIInspector.cpp`), so both create the same
  defaults.
- The AI Assistant window opens an undo transaction when a message is sent and
  commits it when the answer ends (or on Stop, New Chat, Play). Everything
  Claude changes for one message is therefore one undo step. While the answer
  runs, Ctrl+Z waits; changes the user makes meanwhile join that step. MCP
  clients outside the window (Claude Code in a terminal) still get one step
  per tool call.

## UI layouts

`ui_edit` runs the commands of the UI window (`addons/ui/UiEdit.hpp`) on its
working copy. `ui_get` and `ui_preview` read that copy too, so a layout can be
checked before it is saved. Elements are named by their path
(`Health/HealthBar`) or a name that exists only once. Operations:

| `op` | Arguments |
|---|---|
| `add` | `type` (`panel`, `text`, `image`, `bar`, `button`), `name`, `parent` (default: top level), `index` (0 = behind its siblings, default: in front), `fields` |
| `set` | `element` or `elements`, `fields` |
| `remove` | `element` (with everything inside) |
| `rename` | `element`, `name` |
| `move` | `element`, `parent` (`""` = top level), `index`, `keepPlace` (default true: it stays where it is on the screen) |
| `duplicate` | `element`, `name` |
| `order` | `element`, `to`: `front`, `forward`, `backward`, `back` |
| `align` | `elements`, `to`: `left`, `center`, `right`, `top`, `middle`, `bottom`. One element: to its parent, and it is anchored there. Several: to the last one |
| `distribute` | `elements` (three or more), `direction`: `horizontal`, `vertical`; equal gaps, the outer two stay |
| `same_size` | `elements`, `side`: `width`, `height`; the size of the last one |
| `layout` | `limitAspect`, `cancelEvent` (event for Escape and gamepad B while the layout is an open menu) |

`fields` holds only the values to change, in the file format that `ui_get`
shows. Unknown names and values are errors.

```json
{"path": "UI/HUD.kui", "create": true, "save": true, "operations": [
  {"op": "add", "type": "panel", "name": "Health", "fields": {
    "x": {"anchor": "left", "offset": 48, "size": 460},
    "y": {"anchor": "bottom", "offset": 48, "size": 96}}},
  {"op": "add", "type": "text", "name": "Label", "parent": "Health", "fields": {
    "text": {"text": "HEALTH", "size": 26}}},
  {"op": "align", "elements": ["Health/Label"], "to": "middle"}]}
```

A layout is a menu when its object's `UiLayoutComponent` has `menu` on: it then
gets mouse, keys and gamepad instead of the game while it is shown. A button sends
`event` (empty = its name) to `OnEvent` of the scripts on that object. Scripts read
and write elements with `ctx.GetUiText`/`SetUiText`, `GetUiValue`/`SetUiValue` and so
on (`script_api`). Examples: `assets/examples/hud.kui`, `main_menu.kui`,
`pause_menu.kui` with `HudExample` and `GameMenu`.


## Particle effects

A particle effect is a `.prefab` whose root carries emitters or groups them.
`particle_edit` works on the working copy of the particle window, so
`particle_get` and `particle_preview` show a change before it is saved. Objects
are named by `id`, by a name that exists once, or by `index` (`particle_get`).
Operations:

| `op` | Arguments |
|---|---|
| `add` | `template` (`empty`, `fire`, `smoke`, `sparks`, `explosion`, `rain`; default `empty`), `name` (with one emitter): the template's emitters become the root's last children |
| `set` | `object`; `fields` (emitter values in the file format; an object without emitter gets one), `position` `[x, y, z]`, `rotation` `[x, y, z, w]` or `rotationDeg` `[pitch, yaw, roll]`, `name` |
| `rename` | `object`, `name` |
| `duplicate` | `object` (not the root), `name`: the copy, with everything below it, comes right after it |
| `remove` | `object` (not the root), with everything below it |
| `move` | `object`, `before` (an object: it becomes its sibling in front of it; without `before`: last below the root) |
| `select` | `object`: the object whose values the inspector card shows |
| `hide` | `object`, `hidden` (default true): left out of the preview only; not saved, no undo step |

`fields` holds only the values to change; the others keep theirs. Unknown names
are errors.
Size, color and speed run over the particle's life as lists of points, time 0
= born, 1 = dies, linear in between: `sizeOverLifetime` and `speedOverLifetime`
`[{"time", "value"}]` (size as a factor on `startSize`, which is in meters; speed as a factor on the distance flown),
`colorOverLifetime` `[{"time", "color": [r, g, b] (sRGB)}]` and the opacity
apart, as in Unity's gradient: `alphaOverLifetime` `[{"time", "value"}]` (0..1).
A list replaces the whole curve; color points that still carry `"alpha"` give
opacity points too. Older files with sizes in meters (a curve without `startSize`, or
`startSize`/`endSize`), `startColor`/`endColor` and their alphas are converted.
Where particles start: `spawnOffset` (meters, axes of the emitter; also moves the
root, whose own position the scene decides). The look: `blendMode` (`alpha`, `additive`, `premultiplied`, `multiply`),
`startRotation`, `rotationRandom`, `rotationSpeed`, `rotationSpeedRandom` (degrees),
`sizeRandom`, `tint` and `colorVariation` (random between both), `alignment` (`camera`, `flight`, `upright`, `flat`), `velocityStretch` (seconds of flight), `localSpace`,
`softDistance` (meters), `startDelay` (seconds), `frameBlend`, `noiseStrength`
(meters per second) with `noiseFrequency` and `noiseScroll`, `lit` (without a material; a material decides itself), `renderMode` (`image`, `model` with `models`: a list of `path` and `weight`),
`burstCountMax` (above `burstCount`: random between both), `tumble`, `materialPath` (a `.mat`, also with an own shader) and `materialValues` (list of `name` and `value`: numbers of that shader for this emitter), see `PARTICLE_MATERIALS.md`. `particle_preview` lists materials that
cannot be shown in `materialErrors`.
Objects from templates are named in the editor's language (the example below
assumes English); `particle_get` shows the names.

```json
{"path": "Effects/Campfire.prefab", "create": "fire", "save": true, "operations": [
  {"op": "set", "object": "Flames", "fields": {"emitRate": 120, "startSize": 0.3,
    "sizeOverLifetime": [{"time": 0, "value": 1}, {"time": 0.3, "value": 2.3}, {"time": 1, "value": 0.3}]}},
  {"op": "add", "template": "smoke"},
  {"op": "set", "object": "Smoke", "position": [0, 0.8, 0]}]}
```

## Scripts

The assistant writes behaviour as normal project scripts the user can read
and change: `script_api` for the API, `script_create` for the files, its own
file tools for the code, `script_build` until it compiles, `script_attach`,
then `entity_set` on the `ScriptList` for field values. `script_build` shares
`StartProjectScriptBuild` with Play, so both build exactly the same way. Play
stays with the user.

## Later
- Phase 2, still open: reload shaders, one-call measurements.
