# Plan: GPU-driven Geometry – Schritt 1 (Meshlets) und Schritt 2 (Compute-Culling + Indirect)

Stand: 2026-12-13 · Zielbackends: Vulkan, DX11 (DX12 später). OpenGL wird nicht mehr betrachtet.

> **Stand 2026-12-16 (Branch `feat/meshlets`):** Schritt 1 ist umgesetzt und aus dem alten Klon
> nach main portiert. Abweichungen vom Plan unten:
> - meshoptimizer v1.3 liegt in `third_party/meshoptimizer/` und wird als eigene Bibliothek
>   `engine_meshoptimizer` gebaut (ohne Warnungen, `engine_`-Präfix für das SDK-Install).
> - Der Builder verwirft index-degenerierte Dreiecke (`a == b` usw.); Meshlets decken also alle
>   *nicht* degenerierten Dreiecke genau einmal ab. Der klassische Index-Buffer bleibt unverändert.
> - Meshlets ohne Dreieck mit Fläche bekommen eine konservative Sphere um ihre Vertices und
>   `coneCutoff = 1`. Ohne nutzbaren Cone ist `coneAxis = 0`, damit der Test
>   `dot(normalize(apex - cam), axis) >= cutoff` nie verwirft.
> - Der GPU-Meshlet-Cache in `GpuResourceRuntime` ersetzt Einträge bei neuer `geometryRevision`
>   (Hot-Reload) wie der Mesh-Cache.
> - Editor: Debugansicht „Meshlets“ im Ansichtsmenü (MCP: `debug_view "meshlets"`, Bit 25) färbt jedes
>   Meshlet, gemischt mit der Objektposition. Dafür lädt der Renderer den Index-Buffer in Meshlet-Reihenfolge,
>   je Meshlet auf 124 Dreiecke aufgefüllt; der Pixelshader rechnet SV_PrimitiveID / 124. Vulkan braucht
>   dafür das Feature `geometryShader`. Submeshes ohne Meshlets zeigen Blöcke zu 124 Dreiecken.
>   Die Meshlet-Zahl im Inspector fehlt noch.
> - Schritt 2 ist offen und muss mit dem Hi-Z-/GPU-Culling-Pfad in main abgeglichen werden
>   (`addons/forward/GpuOcclusion.*`, `GpuDrawSettings.hpp`, Indirect-Args existieren dort schon).
>   Die Zeilenangaben in Schritt 2 stammen aus dem alten Klon.

## Ziel und Abgrenzung

Heute: CPU-Frustum-Culling pro Objekt (AABB), ein `DrawIndexed` pro `DrawItem`, eigene VB/IB pro Submesh.

Nach Schritt 1 + 2:
- Jedes Submesh trägt beim Import erzeugte **Meshlets** (≤ 64 Vertices, ≤ 124 Dreiecke) mit Bounding-Sphere und Normal-Cone.
- Ein **Compute-Pass** cullt pro Meshlet (Frustum + Backface-Cone) und schreibt die sichtbaren Dreiecke kompaktiert in einen Index-Buffer.
- Gezeichnet wird pro Objekt mit **`DrawIndexedIndirect`**. Material-Binding, Per-Object-CB, Vertex-Buffer und Shader bleiben **unverändert**.

Nicht Teil dieses Plans: Hi-Z-Occlusion (Schritt 3), LODs (Schritt 4), Mesh-Shader (Schritt 5), Draw-Call-Reduktion über einen globalen Objekt-Buffer. Die Datenformate werden aber so angelegt, dass diese Schritte sie ohne Änderung weiterverwenden.

---

## Schritt 1 – Meshlets beim Import

Rein CPU-/Asset-seitig, kein Eingriff in RHI oder Shader. Kann sofort starten.

### 1.1 meshoptimizer einbinden
- Quellen (MIT-Lizenz) nach `third_party/meshoptimizer/` vendoren, analog zu `cgltf`.
- Die `.cpp`-Dateien zu `engine_asset_pipeline` in [CMakeLists.txt](../CMakeLists.txt) hinzufügen (`third_party` ist dort bereits Include-Pfad).
- Benötigte Funktionen: `meshopt_buildMeshletsBound`, `meshopt_buildMeshlets`, `meshopt_computeMeshletBounds`, optional `meshopt_optimizeMeshlet`.

### 1.2 Datentypen – neu: `include/assets/MeshletTypes.hpp`
```cpp
namespace engine::assets {
inline constexpr uint32_t kMeshletMaxVertices  = 64u;
inline constexpr uint32_t kMeshletMaxTriangles = 124u;
inline constexpr float    kMeshletConeWeight   = 0.25f;

struct Meshlet              // 16 B, GPU-Layout identisch
{
    uint32_t vertexOffset;   // in meshletVertices
    uint32_t triangleOffset; // in meshletTriangles (Bytes)
    uint32_t vertexCount;
    uint32_t triangleCount;
};

struct MeshletBounds        // 48 B, GPU-Layout identisch (3 × float4)
{
    float center[3];  float radius;
    float coneApex[3]; float coneCutoff;   // meshoptimizer: 0 = eben, 1 = kein Cone-Culling
    float coneAxis[3]; float pad;
};

struct SubMeshMeshlets
{
    std::vector<Meshlet>       meshlets;
    std::vector<MeshletBounds> bounds;
    std::vector<uint32_t>      meshletVertices;  // lokaler Index → Submesh-Vertexindex
    std::vector<uint8_t>       meshletTriangles; // 3 Bytes/Dreieck, je Meshlet auf 4 B aufgefüllt
    [[nodiscard]] bool Empty() const noexcept { return meshlets.empty(); }
};
}
```
- `SubMeshData` ([AssetRegistry.hpp:42](../include/assets/AssetRegistry.hpp)) bekommt das Feld `SubMeshMeshlets meshlets;`.

### 1.3 Builder – neu: `src/assets/MeshletBuilder.{hpp,cpp}`
- `bool BuildMeshlets(const SubMeshData& sub, SubMeshMeshlets& out);`
- Arbeitet auf `sub.positions` und `sub.indices`. Der Vertex-Buffer bleibt unverändert, Meshlets referenzieren Original-Vertexindizes.
- **Übersprungen** (kein Meshlet-Pfad, alter Draw-Pfad bleibt): Skinned-Submeshes (`boneIndices` nicht leer – Bounds gelten nur in Bind-Pose) und Submeshes unter einer Mindestgröße (Vorschlag: < 256 Dreiecke, Konstante).
- Aufruf in `AssetPipeline` direkt nach `EnsureTangents(sm)` ([AssetPipeline.cpp:489](../src/assets/AssetPipeline.cpp)), bevor die `.kmesh` geschrieben wird.

### 1.4 `.kmesh` Version 2 – [KMeshFormat.hpp](../include/assets/KMeshFormat.hpp), [KMeshSerializer.cpp](../src/assets/KMeshSerializer.cpp)
- `kKMeshVersion = 2`. `KMeshHeader::reserved[0]` wird zu `flags` mit Bit 0 = `HasMeshlets`.
- Pro Submesh nach den Index-Daten (nur wenn Flag gesetzt):
  ```
  [KMeshMeshletDesc]  { meshletCount, vertexRefCount, triangleByteCount, pad }   16 B
  [Meshlet × meshletCount]
  [MeshletBounds × meshletCount]
  [uint32_t × vertexRefCount]
  [uint8_t  × triangleByteCount]
  ```
- Lesen von **v1 bleibt erlaubt**; fehlen Meshlets, werden sie beim Laden neu gebaut (schnell, nur CPU). Die heutige harte Prüfung `hdr.version != kKMeshVersion` ([KMeshSerializer.cpp:269](../src/assets/KMeshSerializer.cpp)) wird zu `version == 1 || version == 2`.

### 1.5 GPU-Upload – [GpuResourceRuntime.cpp](../src/renderer/GpuResourceRuntime.cpp)
- `GpuMeshEntry` bekommt vier optionale Buffer: `meshletBuffer`, `meshletBoundsBuffer` (beide `BufferType::Structured`, `ResourceUsage::ShaderResource`), `meshletVertexBuffer`, `meshletTriangleBuffer` (beide `BufferType::Raw`, `ShaderResource`) sowie `meshletCount`.
- Angelegt im selben Codepfad wie VB/IB (ab Zeile ~1085), nur wenn `!sub.meshlets.Empty()`.

### 1.6 Prüfung Schritt 1
- Neu `tests/test_meshlets.cpp`:
  - jedes Dreieck des Original-Index-Buffers kommt in genau einem Meshlet vor;
  - alle Vertices eines Meshlets liegen in dessen Bounding-Sphere;
  - Limits 64 / 124 eingehalten;
  - `.kmesh` v2 Round-Trip ist bit-identisch, v1-Datei lädt und bekommt Meshlets.
- Debug-Visualisierung: Meshlet-Spheres über `DebugDraw` für das selektierte Objekt (Editor-Toggle), Meshlet-Anzahl im Inspector.

---

## Schritt 2 – Compute-Culling + `DrawIndexedIndirect`

### 2.1 RHI-Erweiterung
| Datei | Änderung |
|---|---|
| [RendererTypes.hpp](../include/renderer/RendererTypes.hpp) | `ResourceUsage::IndirectArgs = 1 << 9`. Neues `struct DrawIndexedIndirectArgs { uint32_t indexCount, instanceCount, firstIndex; int32_t baseVertex; uint32_t firstInstance; };` (20 B, identisch zu D3D11 und Vulkan). |
| [IDevice.hpp](../include/renderer/IDevice.hpp) | `ICommandList::DrawIndexedIndirect(BufferHandle args, uint64_t byteOffset)` (pure virtual). Capability über `SupportsFeature("draw_indexed_indirect")`. |
| `addons/dx11` | `DrawIndexedInstancedIndirect`. In `DX11Resources.cpp` für `IndirectArgs` zusätzlich `D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS` setzen – **mit `|=`**, heute wird `MiscFlags` bei `BufferType::Raw` per `=` überschrieben (Zeile 92). |
| `addons/vulkan` | `vkCmdDrawIndexedIndirect` (drawCount = 1). In `VulkanConverters.cpp`: `IndirectArgs` → `VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT`; `ResourceState::IndirectArg` → `VK_ACCESS_INDIRECT_COMMAND_READ_BIT` / `VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT` (fehlt heute komplett). `IndexBuffer` → `INDEX_READ` / `VERTEX_INPUT` ist bereits vorhanden. |
| `addons/null`, `addons/opengl` | Stub (No-op + einmalige Warnung). |

Vulkan-Features: Für drawCount = 1 und `firstInstance = 0` ist **kein** zusätzliches Feature nötig. `multiDrawIndirect` / `drawIndirectCount` erst bei der späteren Draw-Call-Reduktion.

**DX11-Besonderheiten**
- Ein Buffer, der Index-Buffer und UAV zugleich ist, muss **Raw** sein (`RWByteAddressBuffer`), nicht Structured. Dasselbe gilt für den Indirect-Args-Buffer.
- Vor dem Binden als IB bzw. Args müssen die CS-UAV-Slots explizit gelöst werden (`CSSetUnorderedAccessViews(…, nullptr)`), sonst entfernt D3D11 die Bindung mit Debug-Warnung. Am saubersten in `DX11CommandList::TransitionResource` beim Übergang `UnorderedAccess → IndexBuffer/IndirectArg`.

### 2.2 Culling-Shader – neu: `assets/meshlet_cull.cs.hlsl`
Eine HLSL-Quelle, kompiliert zu `cs_5_0` (DX11) und per DXC zu SPIR-V (Vulkan) – beide Pfade existieren bereits.

Ein Dispatch pro Kandidat-Objekt, 64 Threads/Gruppe, ein Thread pro Meshlet:
```
cbuffer CullObject : b0 { float4x4 world; float4 frustumPlanes[6]; float3 cameraPosWS;
                          uint meshletCount; uint argsIndex; uint outIndexBase;
                          uint flags; /* Bit0: Cone-Culling erlaubt */ }
StructuredBuffer<Meshlet>       meshlets        : t0;
StructuredBuffer<MeshletBounds> bounds          : t1;
ByteAddressBuffer               meshletVertices : t2;
ByteAddressBuffer               meshletTris     : t3;
RWByteAddressBuffer             outIndices      : u0;
RWByteAddressBuffer             args            : u1;

[numthreads(64,1,1)] void main(uint id : SV_DispatchThreadID)
  if id >= meshletCount → return
  Sphere nach World transformieren (radius × max. Achsenskalierung)
  Frustum-Test gegen 6 Ebenen → raus
  wenn Cone erlaubt: dot(normalize(coneApex - cameraPos), coneAxis) >= coneCutoff (in World) → raus
    (meshoptimizer-Konvention: ebene Fläche → cutoff 0, breite Streuung → cutoff 1 = nie cullen)
  base = InterlockedAdd(args[argsIndex].indexCount, triCount*3)
  für jedes Dreieck: 3 lokale Indizes → meshletVertices → outIndices[outIndexBase + base + …]
```
- Die geschriebenen Indizes sind **Submesh-Vertexindizes**: der bestehende Vertex-Buffer und Vertex-Shader funktionieren unverändert.
- Cone-Culling wird abgeschaltet (Flag-Bit 0 = 0) bei: doppelseitigem Material, negativer Determinante (gespiegelt) und nicht-uniformer Skalierung.
- Bekannte Einschränkung: Die Dreiecksreihenfolge im Ergebnis ist nicht deterministisch (Atomics). Für Opaque mit Depth-Test egal; koplanare Flächen können flackern → im Test beobachten.

### 2.3 Neues Addon `addons/meshlet_cull`
Eigenes Addon wie `gtao` / `outline`, mit Feature-Toggle (`config.enabled`, Default aus).

Pro Frame (CPU, nach `BuildDrawLists`):
1. Kandidaten: alle Opaque-`DrawItem`s (nach CPU-Frustum-Culling), deren `GpuMeshEntry` Meshlets hat.
2. Pro Kandidat: `argsIndex` und `outIndexBase` vergeben (Präfixsumme über `gpuIndexCount` = obere Schranke).
3. Args-Buffer mit Startwerten hochladen: `{0, 1, outIndexBase, 0, 0}`.
4. Seitentabelle `MeshletCullFrameData` (Index des DrawItems → `argsIndex`) in `RenderWorldFeatureData` ablegen.

Ressourcen (je Frame-in-Flight eine Kopie, wachsen bei Bedarf):
- `cullIndexBuffer`: `Raw`, `IndexBuffer | UnorderedAccess`.
- `cullArgsBuffer`: `Raw`, `IndirectArgs | UnorderedAccess | CopyDest`.

Frame-Pass `MeshletCull` mit `PassPhase::BeforeOpaque`:
- `Transition(args, CopyDest→UnorderedAccess)`, `Transition(indexBuf, IndexBuffer→UnorderedAccess)`.
- Pro Kandidat: CB setzen, t0–t3, u0–u1 binden, `Dispatch(ceil(meshletCount/64))`.
- `Transition(args → IndirectArg)`, `Transition(indexBuf → IndexBuffer)`.
- Ressourcen im Frame-Graph deklarieren (`DeclaresResource`), damit der Opaque-Pass danach eingeordnet wird.

### 2.4 Forward-Pfad – [ForwardFeature.cpp:748](../addons/forward/ForwardFeature.cpp)
In der Draw-Schleife, nach dem unveränderten Material- und Per-Object-Binding:
```cpp
if (const auto* cull = MeshletCullFrameData::Find(frameData, itemIndex))
{
    cmd->SetVertexBuffer(0, item.gpuVertexBuffer);
    cmd->SetIndexBuffer(cull->indexBuffer, true, 0u);
    cmd->DrawIndexedIndirect(cull->argsBuffer, cull->argsIndex * sizeof(DrawIndexedIndirectArgs));
}
else
    // bisheriger Pfad
```
- `lastIndexBuffer`-Caching beachten (der Cull-IB wechselt mit dem normalen IB ab).
- **Shadow- und Outline-Pässe bleiben in Schritt 2 auf dem alten Pfad.** Shadow-Culling braucht eigene Frustum-Ebenen pro Kaskade und einen Lichtrichtungs-Cone-Test; das kommt als Schritt 2b, wenn 2 stabil ist.

### 2.5 Prüfung Schritt 2
- **Bildgleichheit:** Room-2-Testszene, Screenshot mit Culling an/aus auf DX11 und Vulkan – Pixel-Diff ≈ 0 (bis auf koplanares Flackern).
- **Validierung:** Vulkan Validation Layer (Sync-Validation) und D3D11 Debug Layer ohne Meldungen.
- **Statistik:** Anzahl gecullter Meshlets und Dreiecke pro Frame per Readback (verzögert, nur Debug) im Editor-Stats-Panel.
- **Performance:** GPU-Zeit Opaque-Pass vorher/nachher; CPU-Kosten des zusätzlichen Dispatch pro Objekt messen.
- Fallback-Test: Backend ohne `draw_indexed_indirect` (Null-Backend) → Feature deaktiviert sich mit Warnung.

---

## Reihenfolge und Aufwand (grob)

| # | Paket | abhängig von | Aufwand |
|---|---|---|---|
| 1a | meshoptimizer vendoren, `MeshletTypes`, `MeshletBuilder`, Tests | – | klein |
| 1b | `.kmesh` v2 + v1-Kompatibilität | 1a | klein |
| 1c | GPU-Upload der Meshlet-Buffer, Debug-Visualisierung | 1a | klein |
| 2a | RHI: `IndirectArgs`, `DrawIndexedIndirect` in DX11/Vulkan/Stubs, Vulkan-State-Mapping | – (parallel zu 1) | mittel |
| 2b | `meshlet_cull.cs.hlsl` + Addon + Frame-Pass | 1c, 2a | mittel |
| 2c | Forward-Integration, Bildvergleich, Messung | 2b | klein |

2a ist unabhängig von Schritt 1 und kann parallel laufen.

## Bewusst offene Punkte
1. **Ein Dispatch pro Objekt.** Einfach und ohne Umbau, kostet aber CPU bei vielen kleinen Objekten. Nächster Ausbau: alle Meshlet-Daten in einem globalen Pool-Buffer und ein Dispatch für alle Objekte. Entscheidung nach der Messung in 2c.
2. **Zuordnung DrawItem → Cull-Ergebnis.** Geplant als Seitentabelle in `RenderWorldFeatureData`. Ob der Draw-Index zwischen Build und Execute stabil ist, wird zu Beginn von 2b geprüft; sonst wird ein Feld in `DrawItem` ergänzt.
3. **Speicher des Cull-Index-Buffers.** Obere Schranke = Summe aller Kandidaten-Indizes. Bei großen Szenen gegebenenfalls deckeln; Objekte über dem Budget fallen auf den alten Pfad zurück.
