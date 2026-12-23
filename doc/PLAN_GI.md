# Plan: Surface Cache GI (dynamische diffuse GI ohne Bake)

Stand: 2026-11-28, Paket 5 (Final Gather) gebaut auf `feature/gi-resolve` (uncommittet), Abnahme im Editor offen; Paket 4 (Resolve und Anbindung) auf `feature/gi-resolve`; Paket 3 (Radiance-Cache) abgenommen auf `feature/gi-cache`; Paket 0 (Vorprüfung) auf `feature/gi-vorpruefung`, abgezweigt von
`feature/multi-select-editing` (`ebcd932`). Jede Sitzung der GI-Reihe liest diese Datei zuerst
und trägt am Ende ein, was erledigt ist, was offen bleibt und was vom Plan abweicht.

## Ziel

Dynamische diffuse Global Illumination für **DX11 und Vulkan**, Zielkarte GTX 1660, ohne
Hardware-Raytracing: Strahlen per Compute-Shader gegen eine eigene BVH, Ergebnis in einem
Radiance-Cache im Weltraum (Spatial Hash über Position und Normale), Resolve in halber
Auflösung als eine Textur in den Opaque-Pass (wie GTAO und Kontaktschatten). Specular bleibt
bei Probes und SSR, GTAO bleibt für die Feinverdeckung.

Pakete: 0 Vorprüfung (diese Datei), 1 BVH auf der CPU, 2 Trace-Kern auf der GPU mit
Debug-Ansicht und Messung (Ausstiegspunkt), 3 Radiance-Cache, 4 Resolve und Anbindung,
5 Abstimmung.

## Abweichungen vom Auftrag (mit dem Nutzer abgestimmt am 2026-11-25)

- **OpenGL gibt es nicht mehr.** Der Auftrag spricht von „OpenGL eingefroren, muss weiter
  bauen“. Das Backend ist seit PR #49 (`bd15d0f`, „Remove the OpenGL backend“) aus `main`
  entfernt. Alle OpenGL-Punkte entfallen; geprüft wird nur DX11 und Vulkan.
- **Kein Eintrag in `KOORDINATION.md`.** Die Datei wird seit 2026-11-22 nicht mehr gepflegt
  (nur noch Claude Code, kein Codex-Review). Ergebnisse, Messwerte und Entscheidungen stehen
  hier unter „Stand der Pakete“.
- Branch-Basis ist `feature/multi-select-editing` statt `main` (Wunsch des Nutzers). Die
  fremde Änderung an `projects/DemoProject/Assets/Scenes/car.json` bleibt unangetastet.

## Kurzfassung

| Frage | Ergebnis | Folge |
|---|---|---|
| 1 Atomics | `InterlockedCompareExchange` auf `RWStructuredBuffer<uint>` geht über FXC (DX11, läuft auf WARP korrekt) und DXC (Vulkan, `OpAtomicCompareExchange` im SPIR-V). Test `tests/test_gi.cpp`. | Keine Ausweichlösung nötig. |
| 2 Bindungen Compute | 4 lesende Buffer + bis 3 UAV-**Buffer** passen in die vorhandenen Slots. **Aber:** Vulkan kann keine UAV-Texturen (`SetUnorderedAccess(TextureHandle)` ist ein No-op). | Paket 2 schreibt die Debug-Ausgabe in einen `RWStructuredBuffer`, ein Fullscreen-Pixel-Shader zeigt ihn an. Kein Umbau am Bindungsmodell. |
| 3 Textur-Slot | Neuer `TexSlots::GlobalIllumination = 21`, `COUNT = 22`. Passt in die 24 reservierten Vulkan-Bindings vor `SamplerBase = 40`. | Erst in Paket 4. |
| 4 Normalen | Der Prepass schreibt nur Tiefe. Echte Normalen gibt es nur im Opaque-MRT von SSR (nach Opaque). | Für den Cache-Schlüssel reicht die rekonstruierte Normale (grob quantisiert). Keine Prepass-Ausgabe jetzt. |
| 5 Ort im Frame | Shadow → Sky → DepthPrepass → `AfterDepthPrepass` (GTAO, Kontaktschatten) → Opaque. Dauerhafte Buffer hält das Addon selbst (Vorbild Auto-Exposure), der RenderGraph kennt keine importierten Buffer. | Cache-Update und Resolve in `AfterDepthPrepass`. |
| 6 Mesh-Daten | Positionen und Indizes bleiben nach dem Upload auf der CPU. Entity → `MeshComponent` → `MeshAsset::submeshes`, Welt-Matrix aus `WorldTransformComponent`, geskinnt = `SkinComponent` oder `MeshAsset::HasSkinning()`. | `MeshComponent` liegt im Addon `mesh_renderer`, nicht im Kern (siehe Paket 1, Ort). |
| 7 Materialwerte | `MaterialAsset::WithGraphTextures()` liefert die Graph-Näherung schon heute (für Custom-Shader). | Mittelwert per kleinem GPU-Pass aus dem kleinsten Mip (BC-Formate!), siehe unten. |
| 8 Addon-Muster | 11 Stellen außerhalb des Addons, Liste unten. | Paket 2. |
| 9 Änderungen | Pro Entity `TransformComponent::worldVersion`, global `World::StructureVersion()`. Keine fertige Änderungsliste. | TLAS merkt sich pro Instanz die zuletzt gesehene `worldVersion` und Mesh-Handle; Vergleich O(N) pro Frame. |
| 10 Statisch | Es gibt kein Kennzeichen. | Automatisch (N Frames unbewegt), wie vom Nutzer bevorzugt. |
| 11 Schatten/Lichter | Shadow Map und `PerFrame`-CB sind im Compute lesbar; die CSM-Daten liegen im `PerFrame`-CB, nicht in `ShadowLights`/`ShadowViews`. **Sampler** sind unter Vulkan nur im Fragment-Stage sichtbar, und die Schattenfunktionen hängen an `ddx`/`ddy`. | Für Paket 3: Sampler-Range auch für Compute freigeben (1 Zeile) und die CSM-Abfrage in eine eigene Include-Datei ohne Ableitungen ziehen. |
| 12 Letzter Frame | Keine Kopie des letzten Frames, keine Motion Vectors, keine alte View-Projection. `GTAOComposite` ist eine Kopie **desselben** Frames. | Das GI-Addon muss Kopie und alte Matrix selbst halten (Paket 5). |
| 13 Probes/IBL | Lokale Probes: Irradiance als SH über `Load` aus `t19` – im Compute ohne Sampler lesbar. IBL-Irradiance ist eine Cubemap und braucht einen Sampler. | Mit der Sampler-Freigabe aus Frage 11 beides lesbar (Paket 3). |

**Empfehlung:** Paket 1 und Paket 2 können **ohne Änderung am Bindungsmodell** starten, mit
einer Auflage für Paket 2: Ausgaben von Compute-Passes nur als `RWStructuredBuffer`, nicht als
`RWTexture2D` (Vulkan-Backend unterstützt keine Storage-Images). Änderungen am Bindungsmodell
werden erst in Paket 3 (Sampler für Compute) und Paket 4 (Textur-Slot 21) nötig, beide klein.

## Befunde im Detail

### 1. Shader-Sprache und Atomics

- Übersetzungspfade: `src/renderer/ShaderCompilerShared.cpp:895-925` (`CompileBackendArtifact`).
  - DX11: `CompileToD3DBytecode` (`src/renderer/ShaderCompilerD3D.cpp:205`), Profil `cs_5_0`
    (`ShaderCompilerD3D.cpp:171`), FXC über `D3DCompile`.
  - Vulkan: HLSL geht **nicht** über shaderc/glslangValidator, sondern über
    `dxc.exe -spirv` (`ShaderCompilerShared.cpp:907-908`,
    `src/renderer/ShaderCompilerDXC.cpp:167-276`, Profil `cs_6_0`, `-fvk-use-dx-layout`,
    Register-Verschiebungen aus `BindingRegisterRanges`). shaderc/glslang ist nur der Pfad für
    GLSL-Quellen (`ShaderCompilerSPIRV.cpp`). Der Kommentar in `ShaderCompilerDXC.cpp:162-165`
    nennt veraltete Verschiebungen (SMP 32); maßgeblich ist der Code, der
    `BindingRegisterRanges` liest (`ShaderCompilerDXC.cpp:229-245`).
- Test: `tests/test_gi.cpp`, Suite „GI“ in `krom_tests`.
  - Shader: offene Adressierung mit linearem Sondieren, 256 Threads fügen 37 verschiedene
    Schlüssel über `InterlockedCompareExchange` ein und zählen mit `InterlockedAdd`.
  - DX11: übersetzt mit FXC, **ausgeführt auf WARP**; jeder Schlüssel steht genau einmal in
    der Tabelle, die Zähler stimmen (7 bzw. 6 pro Schlüssel, Summe 256).
  - Vulkan: übersetzt mit DXC; das SPIR-V enthält `OpAtomicCompareExchange` (Opcode 230) und
    `OpAtomicIAdd` (234). Ohne `dxc.exe` wird der Teil übersprungen (wie die vorhandenen
    Shader-Tests).
  - Nicht geprüft: Ausführung des SPIR-V auf einer echten Vulkan-GPU (der Testlauf hat kein
    Vulkan-Device). Das holt Paket 2 mit dem GPU-gegen-CPU-Vergleich nach.
- Ergebnis Testlauf: siehe „Stand der Pakete“.
- Ausweichlösung nicht nötig. Falls ein Treiber Probleme macht: Einfügen in zwei Schritten
  (`InterlockedMax` auf einen Schlüssel-Buffer, dann Prüfen) oder Einfügen auf der CPU aus der
  Readback-Liste des letzten Frames.

### 2. Bindungen im Compute-Pass

- Layout: `BuildEnginePipelineBindingLayout` (`include/renderer/ShaderBindingModel.hpp:796-815`).
  Ein einziges Descriptor-Set für alle Pipelines; Range 5 (UAV, 8 Slots, Compute) und Range 6
  (Buffer-SRV, 16 Slots, Vertex|Fragment|Compute).
- Die fachlichen Namen in `BufSRVSlots` (9-15) sind nur Konvention der Szenen-Passes. In einem
  reinen Compute-Pass ist jeder Slot frei. Vorschlag für Paket 2: Buffer-SRV 0..3 für
  TLAS-Knoten, BLAS-Knoten, Dreiecke, Instanzen; UAV 0..2 für Ausgaben.
- **DX11:** Buffer-SRV und Textur-SRV teilen sich den `t`-Registerraum
  (`addons/dx11/DX11CommandList.cpp:303,316`, beide `CSSetShaderResources(slot)`). Liest ein
  Pass zusätzlich Texturen (Tiefe, Shadow Map), dürfen sie nicht auf `t0..t3` liegen – z. B.
  Tiefe auf `PassSRV0` (t8), Shadow Map auf `ShadowMap` (t4).
- **Vulkan:** Buffer-SRVs liegen auf Binding `64 + slot` und müssen im Shader mit
  `KROM_BUFFER_SRV(type, name, slot)` aus `shaders/krom_platform.hlsl:8` deklariert werden
  (sonst landet `register(tN)` auf dem Textur-Binding `16 + N` mit falschem Typ). Vorbild:
  `addons/forward/ForwardPlusLighting.cpp:52,70`.
- **Vulkan, UAV:** Range 5 wird als `VK_DESCRIPTOR_TYPE_STORAGE_BUFFER` angelegt
  (`addons/vulkan/VulkanDevice.cpp:64`, `VulkanCommandList.cpp:84`) und nur mit Buffern
  beschrieben (`VulkanCommandList.cpp:1593-1610`). `SetUnorderedAccess(slot, TextureHandle)`
  ist ein No-op (`VulkanCommandList.cpp:1348-1353`). Unter DX11 geht beides
  (`DX11CommandList.cpp:322-346`). **Folge:** Compute-Passes können unter Vulkan keine Textur
  beschreiben. Für Paket 2 (Debug-Ansicht) und Paket 4 (Resolve) heißt das: Ergebnis als
  `RWStructuredBuffer`, Darstellung/Weitergabe über einen Fullscreen-Pixel-Shader, der den
  Buffer liest (Buffer-SRVs sind im Fragment-Stage sichtbar), oder den Resolve gleich als
  Fullscreen-Pixel-Pass bauen (so machen es GTAO und Kontaktschatten).
- Storage-Images in Vulkan nachzurüsten hieße: eigene Binding-Range für UAV-Texturen
  (ein Binding kann nicht zugleich `STORAGE_BUFFER` und `STORAGE_IMAGE` sein), Layout-Übergang
  nach `GENERAL`, Fallback-Image. Das ist eine Änderung am Bindungsmodell und am
  DescriptorSetLayout; für dieses Vorhaben nicht nötig.
- Barrieren: Vulkan setzt nach jedem `Dispatch` eine globale Speicherbarriere
  Compute → Compute|Fragment (`VulkanCommandList.cpp:1742-1764`); DX11 braucht keine.
- DescriptorSetLayout: unverändert, solange keine Slots dazukommen. Alle Buffer-SRV- und
  UAV-Bindings sind `PARTIALLY_BOUND` (`VulkanDevice.cpp:713-722`), ungebundene Slots stören
  also nicht.

### 3. Textur-Slot für das GI-Ergebnis (Paket 4)

- `TexSlots` endet bei `ContactShadow = 20`, `COUNT = 21`
  (`include/renderer/ShaderBindingModel.hpp:94-96`). t14/t15 sind in Forward+ durch
  `ShadowLights`/`ShadowViews` belegt (DX11 teilt den `t`-Raum), t16/t17 durch den
  Materialgraph, t18/t19 durch die Probes. **Richtig ist `GlobalIllumination = 21`,
  `COUNT = 22`.**
- Vulkan: Textur-Bindings liegen auf `16 + slot`; `SamplerBase = 40` lässt Platz für
  24 Texturen (`ShaderBindingModel.hpp:162-163`). Slot 21 → Binding 37, passt. Für Slot 23
  wäre Schluss, danach müsste `SamplerBase` wandern.
- Zu ändern (Vorlage Kontaktschatten):
  1. `include/renderer/ShaderBindingModel.hpp`: Slot und `COUNT`. Alle Arrays und Schleifen
     über `TexSlots::COUNT` wachsen mit (`addons/dx11/DX11CommandList.cpp:92-95`,
     `addons/vulkan/VulkanCommandList.cpp:173,610,657,1414,1509`,
     `src/renderer/ShaderCompilerShared.cpp:210`, `src/renderer/ShaderRuntimeMaterials.cpp:634`).
  2. Addon: `ctx.recipe.opaqueInputs.push_back({ "<Name>", TexSlots::GlobalIllumination })`
     (Vorbild `addons/contact_shadow/ContactShadowPass.cpp:412`).
  3. Ersatztextur: macht `ForwardFeature` schon generisch. Fehlt die Ressource, wird die
     Weiß-Textur gebunden (`addons/forward/ForwardFeature.cpp:1486-1499`), im Transparent-Pass
     immer Weiß (`ForwardFeature.cpp:1675-1682`). Vulkan ersetzt ungebundene 2D-Slots durch
     seine 2D-Ersatztextur (`VulkanCommandList.cpp:114-128,657-661`). **Weiß ist für
     Irradiance falsch**, also braucht der Shader ein Freigabe-Bit im Frame-Parameterblock
     (wie `lightIndexPlusOne` beim Kontaktschatten, `ContactShadowFeature.cpp:56-61`), sonst
     die heutige Probe/IBL-Irradiance.
  4. Shader: `shaders/pbr_lit.ps.hlsl:16` und `shaders/pbr_forward_plus.ps.hlsl:38`
     (`Texture2D ... : register(t21)`), diffuse Irradiance dort ersetzen.
  5. Depth-Prepass: läuft nur, wenn ein `AfterDepthPrepass`-Contributor eine Opaque-Eingabe
     anmeldet (`ForwardFeature.cpp:2132`). Mit der GI-Opaque-Eingabe ist das automatisch so.
- OpenGL: entfällt (siehe Abweichungen).

### 4. Tiefe und Normalen

- Der Depth-Prepass ist ein reiner Tiefen-Pass: die PBR-Shader haben in der
  `KROM_DEPTH_PREPASS`-Variante `void main(PSInput IN)` ohne Farbausgabe
  (`shaders/pbr_lit.ps.hlsl:633-637`), der Pass ist `depthOnly`
  (`addons/forward/StandardFramePipeline.hpp:609-617`).
- Echte Normalen gibt es nur als MRT-Ausgabe des **Opaque**-Passes, wenn SSR an ist
  (`SsrNormalRoughness`, `shaders/pbr_ssr_output.hlsl`, `addons/ssr/SsrPass.cpp:630-641`).
  Das liegt nach dem Opaque-Pass, also zu spät für einen Resolve vor Opaque, wäre aber für
  den Cache-Update des **nächsten** Frames nutzbar.
- GTAO rekonstruiert die Normale aus der Tiefe (`addons/gtao/GtaoPass.cpp:176`,
  `ReconstructNormal`), mit Kantenbehandlung über kleinere Tiefendifferenz.
- Bewertung: Der Cache-Schlüssel braucht nur eine grob quantisierte Normale (z. B. 6 Richtungen
  oder Oktaeder mit 3 bis 4 Bit pro Achse). Dafür reicht die rekonstruierte Normale. Fehler
  entstehen an Silhouetten und auf Normal-Maps; beides ist für diffuse GI unkritisch, weil der
  Resolve ohnehin über mehrere Pixel filtert. **Empfehlung: keine Normalen-Ausgabe im
  Prepass**, vorerst rekonstruieren wie GTAO.
- Falls sich Paket 4 als zu unruhig erweist: Normalen-Ausgabe im Prepass (eine RG16-Oktaeder-
  Textur). Kosten: ein zusätzliches Ziel im Prepass, ~4 MB bei 1080p, Bandbreite ~8 MB/Frame;
  die Prepass-Variante muss Normal-Maps auswerten (Pixel-Shader wird teurer, bisher
  `void main`). Betroffen: `shaders/pbr_lit.ps.hlsl`, `shaders/pbr_forward_plus.ps.hlsl`,
  `shaders/lit.ps.hlsl`, `shaders/quad_unlit.ps.hlsl` (alle mit `KROM_DEPTH_PREPASS`),
  `addons/forward/StandardFramePipeline.hpp` (Prepass mit Farbziel statt `depthOnly`),
  `addons/forward/ForwardFeature.cpp` (Pipeline-Formate des Prepass),
  `src/renderer/ShaderCompiler.cpp` (ggf. neue Variante), Materialgraph-Shader.

### 5. Ort im Frame und im RenderGraph

- Reihenfolge (`addons/forward/StandardFramePipeline.hpp:300-340` und `588-619`): Shadow →
  Sky → DepthPrepass → Passes der Phase `AfterDepthPrepass` → Opaque → Scene-Outputs (SSR-MRT)
  → `BeforeTransparent` → Transparent/Partikel/Debug → `AfterOpaque` → Postprocess.
- GTAO hängt in `AfterDepthPrepass` (`addons/gtao/GtaoFeature.cpp:51`) und meldet sein
  Ergebnis als Opaque-Eingabe auf `PassSRV0` an (`addons/gtao/GtaoPass.cpp:560`); sein
  Composite liegt in `BeforeTransparent` (`GtaoFeature.cpp:52`). Kontaktschatten:
  `AfterDepthPrepass` (`addons/contact_shadow/ContactShadowPass.hpp:66`), Eingabe auf t20.
- `src/renderer/FrameGraphStage.cpp` sammelt nur die Contributors und bildet den
  Topologie-Schlüssel (`FrameGraphStage.cpp:52-54,120`); die Phasen ordnet `ForwardFeature`
  (`addons/forward/ForwardFeature.cpp:2106-2118`).
- Neue Passes: Cache-Update (Compute) und Resolve (Fullscreen-PS, halbe Auflösung) beide in
  `AfterDepthPrepass`. Die Shadow Map ist dann geschrieben (Shadow-Pass steht vorne). Die
  Reihenfolge innerhalb einer Phase folgt der Registrierung der Features; GI braucht nichts
  von GTAO oder Kontaktschatten.
- Dauerhafte Ressourcen:
  - Der RenderGraph kennt `ImportRenderTarget`, `ImportTexture`, `ImportHistoryPair`
    (Texturen/RTs mit Ping-Pong) (`include/rendergraph/RenderGraph.hpp:189-233`), aber **keinen
    Import für Buffer**.
  - Vorbild für dauerhafte Buffer ist die Auto-Exposure: Das Addon legt die Buffer selbst über
    `IDevice` an, hält sie über Frames und bindet sie im Executor direkt
    (`addons/forward/ForwardFeature.cpp:467-621,1036-1049`). Der RenderGraph sieht sie nicht;
    Barrieren sind dank der Dispatch-Barriere (Frage 2) unter Vulkan abgedeckt, DX11 braucht
    keine. **So soll es der Cache auch machen.**
  - Uploads mit `IDevice::UploadBufferData` (`include/renderer/IDevice.hpp:159`). Ein Buffer,
    den die GPU im vorigen Frame noch liest, darf nicht ohne Weiteres überschrieben werden
    (siehe Erinnerung FrameRingBuffer, 2026-11-18). Für TLAS/Instanzen in Paket 2 prüfen.

### 6. Mesh-Daten für die BVH

- `SubMeshData` (`include/assets/AssetRegistry.hpp:45-61`): `positions` (3 float/Vertex),
  `indices` (uint32), `materialIndex`, optional `boneWeights`/`boneIndices`.
- Die CPU-Daten bleiben nach dem GPU-Upload erhalten. Der `.kmesh`-Lader füllt neben
  `rawInterleavedBytes` auch `positions` usw. (`src/assets/KMeshSerializer.cpp:398-420`), der
  Upload liest nur (`src/renderer/GpuResourceRuntime.cpp:1132-1144`), nirgends werden
  `positions` gelöscht. Auch `MeshSceneQueries` verlässt sich darauf
  (`addons/mesh_renderer/MeshSceneQueries.hpp:43-46`).
- Weg von der Entity:
  - `MeshComponent::mesh` (`addons/mesh_renderer/MeshRendererComponents.hpp:12-25`) →
    `AssetRegistry::meshes.Get(handle)` → `MeshAsset::submeshes` (`AssetRegistry.hpp:63-66`),
    nur wenn `state == AssetState::Loaded`.
  - Welt-Matrix: `WorldTransformComponent::matrix` und `inverse`
    (`include/ecs/Components.hpp:56-63`).
  - Welt-AABB: `BoundsComponent::centerWorld/extentsWorld` (`Components.hpp:111-120`).
  - Material: `MaterialComponent::FindSlotOverride(submesh)` bzw. `material`, sonst
    `MeshAsset::materialHandles[sub.materialIndex]`. Achtung: Handles liegen mal im
    Registry-, mal im Runtime-Raum (Erinnerung „Material-Handle-Räume“); für Paket 1 reicht
    eine Kennung pro Submesh, Paket 3 löst sie wie die Extraktion auf
    (`addons/mesh_renderer/MeshRendererExtraction.*`).
  - Sichtbarkeit: `MeshComponent::visible` (und vererbte Aktivierung).
- Geskinnt: `SkinComponent` an der Entity (`addons/animation/AnimationComponents.hpp:25`)
  oder `MeshAsset::HasSkinning()` (`AssetRegistry.hpp:75-81`). Beides prüfen; das zweite geht
  ohne Abhängigkeit vom Animations-Addon.
- **Folge für Paket 1:** `MeshComponent` liegt im Addon `mesh_renderer`, nicht im Kern. Der
  Kern (`include/collision`) darf ihn nicht kennen. Die BVH selbst (BLAS, TLAS, Traversierung)
  gehört in den Kern; das Einsammeln der Instanzen aus dem ECS gehört nach
  `addons/mesh_renderer` (neben `MeshSceneQueries`).

### 7. Materialwerte am Treffpunkt (nur Vorschlag)

- Am Treffpunkt reicht eine mittlere Albedo und Emission pro Material-Slot.
- Grundlage gibt es schon: `MaterialAsset::WithGraphTextures()`
  (`include/assets/AssetRegistry.hpp:343-353`) löst einen verlinkten Graph auf seine Texturen
  auf – genau die Näherung, die Custom-Shader heute bekommen. `RuntimeEmissive()`
  (`AssetRegistry.hpp:335-340`) liefert die Emission.
- Vorschlag: albedo = `baseColorFactor` × Mittelwert der Basisfarb-Textur, emission =
  `RuntimeEmissive()` × Mittelwert der Emissions-Textur.
- Mittelwert **auf der GPU** bestimmen, nicht aus `TextureAsset::pixelData`: die Texturen
  liegen oft BC1/BC3/BC7-komprimiert vor (`AssetRegistry.hpp:104-112`), BC7 auf der CPU zu
  dekodieren lohnt nicht. Ein winziger Compute-Pass liest pro Material den kleinsten Mip mit
  `Load` (kein Sampler nötig) und schreibt in die Materialtabelle. Nur bei neuem Material oder
  geänderter Material-Revision.
- Materialgraphen (2026-12-23): Der Pass wertet den Graphen mit demselben Shader-Code aus wie
  das sichtbare Bild (`shaders/pbr_material_graph.hlsl`, `KROM_GRAPH_COMPUTE`), an 8 × 8 Punkten
  über die Mesh-Koordinaten, und mittelt Farbe, Emission, Metall- und Specular-Anteil. Vorher
  zählten nur die Faktoren des Materials: Ein Würfel mit Graph-Textur warf das Licht einer alten
  Grundfarbe zurück. Graphen, deren Farbe von der Zeit abhängt, werden laufend neu berechnet
  (höchstens 16 pro Frame), nur wandernde Texturen nicht. Grenzen: Positions-Knoten werden über
  64 m gemittelt statt am Ort des Objekts, ausgestanzte Flächen zählen mit.

### 8. Addon-Muster (Vorlage GTAO / Kontaktschatten)

Neues Addon `addons/surface_cache`:

1. Dateien: `CMakeLists.txt`, `SurfaceCacheFeature.{hpp,cpp}`, `SurfaceCachePass.{hpp,cpp}`
   (wie `addons/gtao`, `addons/contact_shadow`). Bibliothek `engine_surface_cache`, Abhängigkeiten
   wie `addons/gtao/CMakeLists.txt` (engine_core, engine_rendergraph_layer,
   engine_renderer_runtime_layer, engine_shader_layer, engine_forward) plus
   `engine_mesh_renderer` für die Instanzen.
2. Root-`CMakeLists.txt`: `add_subdirectory` (Kontaktschatten: Zeile 412), Linken in den
   Editor-/Runtime-Zielen (455, 508, 671), Include-Pfad (692), `krom_tests` (922).
3. Feature: `IEngineFeature` mit `RegisterPassContributor` und ggf.
   `RegisterFrameParameterBlock` + `RegisterFrameConstantsContributor`
   (`addons/contact_shadow/ContactShadowFeature.cpp:85-90`); `Create...Feature(&resources)`
   gibt die geteilten Einstellungen an den Host.
4. Registrierung: Editor `app/KromEditorApp.cpp:1919` (Schalter `enableContactShadows` in
   `KromEditorApp.hpp:65`), Runtime `src/app/KromWrapper.cpp:912` (Schalter in
   `include/krom.h:160`).
5. Projekt-Einstellungen (`rendering`-Block): `include/core/ProjectSettings.hpp:51-55`
   (Felder), `229-234` (Lesen mit Grenzen), `396-400` (Schreiben).
6. Runtime-Anwendung: `src/app/KromRenderSettings.cpp:84-91` (`KromRenderSettings`),
   Editor `app/KromEditorApp.cpp:6223-6230`.
7. Editor-Oberfläche: Projekteinstellungen → Rendering, eigener Abschnitt
   (`addons/editor/EditorUIProject.cpp:1596-1614`), Verfügbarkeit über
   `EditorFrameContext` (`KromEditorApp.cpp:3814`).
8. Script-Schalter (optional): `addons/script/IRenderSettingsService.hpp:62`,
   `include/krom.h:389-391`.
9. Debug-Ansicht: Kontaktschatten nutzt Bits in `debugFlags` (`pbr_lit.ps.hlsl:143-144`) und
   Tasten in `KromEditorApp.cpp:3226-3227`; die Probes ein Feld `debugView` in ihren
   Einstellungen (`addons/probes/ProbeFeature.hpp:42,68`), das über den Frame-Parameterblock
   in den Shader geht. Für die GI-Debug-Ansicht (Paket 2) passt das Probe-Muster.
10. Nicht verfügbar: früher OpenGL-Prüfung; heute über `IDevice::GetComputeRuntime()`
    (`computePipelinesSupported`, Vorbild `ForwardFeature.cpp:564-566`).

### 9. Änderungsverfolgung

- `TransformComponent` hat `dirty`, `localVersion`, `worldVersion`, `parentWorldVersion`
  (`include/ecs/Components.hpp:31-34`). `TransformSystem::Update` erhöht `worldVersion`, wenn
  die Entity selbst oder ein Elternteil sich geändert hat (`src/scene/TransformSystem.cpp:41-49`).
  `UpdateCount()` zählt die geänderten Transforms des letzten Updates – aller Entities, auch
  Kamera und Lichter, also als „hat sich etwas bewegt“-Signal zu grob.
- `BoundsComponent` merkt sich `lastTransformVersion` und `localDirty`
  (`Components.hpp:111-120`, `src/scene/BoundsSystem.cpp:41-52`).
- `World::StructureVersion()` steigt bei jedem `CreateEntity`, `DestroyEntity`, `Add`,
  `Remove` (`include/ecs/World.hpp:85,117`, `src/ecs/World.cpp:57,86,131`) – auch für
  Komponenten, die nichts mit Meshes zu tun haben.
- Es gibt **keine fertige Änderungsliste** und keine alte AABB. Ableitbar ist sie aber billig:
  Die TLAS hält pro Instanz (Entity + Submesh) die zuletzt gesehene `worldVersion`, das
  Mesh-Handle, `geometryRevision` des Meshes und die alte Welt-AABB. Pro Frame:
  - `StructureVersion` unverändert und keine `worldVersion` anders → nichts zu tun. Der
    Vergleich ist ein Lauf über die Instanzen (O(N), bei 10 000 Instanzen einige µs).
  - Bei geänderter `StructureVersion` zusätzlich Abgleich der Entity-Menge (neu/entfernt).
  - Mesh-Tausch an einer vorhandenen Entity ändert die `StructureVersion` **nicht**, deshalb
    auch das Mesh-Handle vergleichen.
- Damit sind (a) „überhaupt etwas geändert“ und (b) „welche Instanzen, alte und neue AABB“
  ohne Eingriff in Transform- oder Bounds-System lieferbar.

### 10. Statisch oder beweglich

- Kein Kennzeichen vorhanden: weder an `MeshComponent`
  (`addons/mesh_renderer/MeshRendererComponents.hpp:12-25`) noch an Entities (Suche nach
  `isStatic`/`StaticComponent` ohne Treffer).
- Automatisch (N Frames unbewegt = ruhend): kein Eingriff in Datenmodell, Serialisierung,
  Editor; funktioniert auch für Objekte, die Scripts gelegentlich bewegen. Nachteile: am Anfang
  ist alles „bewegt“ (N Frames Anlauf), und ein Objekt, das nach langer Ruhe einmal bewegt
  wird, kostet einen Neubau/Refit – beides harmlos. Bewertung: **passt**, so umsetzen.
- Ausdrückliches Kennzeichen: würde Editor-Feld, Szenen-Serialisierung, Prefab-Overrides und
  Script-API berühren, schützt aber nicht vor Fehlbedienung (statisch markiert und trotzdem
  bewegt). Nur sinnvoll, falls Paket 5 eine getrennte BVH für ruhende Instanzen braucht und
  der Automatismus dort flattert.

### 11. Schatten und Lichter im Compute-Pass

- Wo die Daten liegen:
  - CSM-Daten (`shadowViewProjArray`, `shadowViewRect`, `shadowLightMeta`, Kaskaden)
    stehen im `PerFrame`-CB `b0` (`shaders/pbr_lit.ps.hlsl:31-60`), nicht in den
    Buffer-SRVs. `ShadowLights`/`ShadowViews` (BufSRV 14/15) sind die Forward+-Variante.
  - Lichter: `lights[7]` im `PerFrame`-CB, für Forward+ zusätzlich `LightBuffer` (BufSRV 10),
    den schon der Forward+-Culling-Compute-Shader liest
    (`addons/forward/ForwardPlusLighting.cpp:70`).
  - Die Shadow Map ist eine Textur auf t4, nach dem Shadow-Pass im Zustand
    Tiefe-Lesen; Vulkan-Layout `DEPTH_STENCIL_READ_ONLY_OPTIMAL` ist zum Lesen im Shader
    gültig.
- Bindbarkeit: `PerFrame`- und `PerPass`-CB sind für Compute sichtbar
  (`ShaderBindingModel.hpp:800,803`), Texturen auch (`:805`), Buffer-SRVs auch (`:808`).
  **Sampler nicht:** Range 7 hat nur `ShaderStageMask::Fragment` (`:810`). Unter DX11 bindet
  `SetSampler(..., Compute)` trotzdem (`DX11CommandList.cpp:355`), unter Vulkan fehlt
  `VK_SHADER_STAGE_COMPUTE_BIT` am Sampler-Binding (`VulkanDevice.cpp:700-708`) – ein
  Compute-Shader mit Sampler wäre ein Validierungsfehler.
- Die Schattenfunktionen sind nicht für Compute geschrieben: `KromShadowDepthGradient` nutzt
  `ddx`/`ddy` (`shaders/shadow_receiver.hlsl:2-13`, in `cs_5_0` nicht erlaubt), die
  CSM-Auswahl und Filter stehen **im** PBR-Shader (`shaders/pbr_lit.ps.hlsl:356-572`), nicht in
  einer Include-Datei, und brauchen `sPoint` bzw. `shadowSampler`.
- Für Paket 3 nötig (klein, beides kein Umbau):
  1. Sampler-Range auch für Compute sichtbar machen (`ShaderBindingModel.hpp:810`,
     `| ShaderStageMask::Compute`). Das ändert den Hash des Layouts, sonst nichts.
     Alternative ohne Änderung: Shadow Map mit `Load` statt `SampleLevel` lesen (bilinear von
     Hand, wie `CompareShadowManualBilinear` es ohnehin tut).
  2. Kaskadenwahl + einfacher bilinearer Vergleich in eine eigene Datei
     (`shaders/shadow_csm_lookup.hlsl` o. ä.) ziehen, ohne Ableitungen (Gradient = 0, etwas
     mehr konstanter Bias). Die PBR-Shader können sie mitbenutzen; deren Filter (Poisson,
     PCSS, Tent) bleiben, wo sie sind.

### 12. Szenenfarbe des letzten Frames

- `GTAOComposite` (`addons/ssr/SsrPass.hpp:47-50`) ist eine Kopie von `HDRSceneColor`
  **desselben** Frames nach Opaque (für Overlays und Tonemap), eine transiente Ressource des
  RenderGraph. GTAO legt sie an, sonst SSR (`addons/ssr/SsrPass.cpp:642-757`). Ohne GTAO und
  SSR gibt es sie nicht, und über das Frame-Ende hinaus lebt sie nie.
- Keine Motion Vectors, keine View-Projection des letzten Frames (Suche nach
  `prevViewProj`/`previousViewProj` ohne Treffer). `PerFrame` hat nur die aktuelle
  (`pbr_lit.ps.hlsl:33-36`).
- Folge: Für die Bildsuche (Paket 5) muss das GI-Addon selbst eine dauerhafte Kopie der
  Szenenfarbe (halbe Auflösung reicht) und der Tiefe am Ende des Frames anlegen, z. B. über
  `ImportHistoryPair` (Texturen gehen, Frage 5), und die alte View-Projection im eigenen
  Frame-Parameterblock mitführen.

### 13. Startwert aus Probes und IBL

- Lokale Probes: Irradiance steht als SH (9 Koeffizienten) in `tFeatureTexture` (t19) und wird
  mit `Load` gelesen (`shaders/pbr_local_probe.hlsl:43-60`) – kein Sampler, im Compute
  lesbar. Die Cubemap-Array t18 (Specular) braucht `SampleLevel` und einen Sampler.
- Die Probe-Texturen kommen nicht über einen festen Slot, sondern über die Frame-Daten
  `ForwardSceneBindings` (`addons/probes/ProbeFeature.cpp:451-509`); ein Compute-Pass muss sie
  dort abholen und selbst binden. Probe-Anzahl/Flags im Frame-Parameterblock 1
  (`pbr_local_probe.hlsl:17-19`).
- IBL-Irradiance ist eine `TextureCube` auf t5 und braucht einen Sampler. Mit der
  Sampler-Freigabe aus Frage 11 lesbar; ohne sie nicht (für `TextureCube` gibt es kein `Load`).
  Alternative: einmal pro Umgebungswechsel SH aus der Irradiance-Cubemap bestimmen.
- Folge: Probes als Startwert neuer Cache-Zellen gehen sofort, IBL nach der kleinen
  Sampler-Änderung (Paket 3).

## Risiken

| Risiko | Einschätzung | Gegenmittel |
|---|---|---|
| Strahlenbudget auf der 1660 reicht nicht | offen, entscheidet Paket 2 | Ausstiegspunkt nach Paket 2; kürzere Strahlen, breitere Knoten, kompaktere Dreiecke |
| Vulkan ohne UAV-Texturen | sicher (Befund 2) | Ausgaben als Buffer, Resolve als Pixel-Pass |
| DX11: Buffer- und Textur-SRVs teilen `t0..t20` | sicher | Slots pro Pass planen (Befund 2) |
| Uploads in Buffer, die die GPU noch liest (Vulkan) | mittel | Ring/Doppelpuffer für TLAS und Instanzen (Paket 2) |
| BVH-Speicher bei großen Szenen | mittel | Nur BLAS geladener, nicht geskinnter Meshes; Speicher im Messlog ausweisen |
| Rekonstruierte Normale zu unruhig | gering | Normalen-Ausgabe im Prepass (Befund 4) |
| Weiß-Fallback für die GI-Textur | sicher, wenn übersehen | Freigabe-Bit im Parameterblock (Befund 3) |
| Doppelte Abdunklung GI + GTAO | mittel | Paket 5 (GTAO-Stärke anpassen) |
| Materialgraph-Näherung (prozedural) | gering | erledigt: Mittelwert des Graphen per GPU |

## Ort der BVH (für Paket 1)

- `include/collision/MeshBvh.hpp`, `src/collision/MeshBvh.cpp`: BLAS aus Positionen/Indizes,
  ohne ECS.
- `include/collision/SceneBvh.hpp`, `src/collision/SceneBvh.cpp`: TLAS über eine Liste von
  Instanzen (Kennung, BLAS, Matrix, AABB, Version), Änderungsliste, Versionsnummer,
  CPU-Traversierung. Kein Wissen über `MeshComponent`.
- `addons/mesh_renderer/MeshSceneBvh.{hpp,cpp}`: sammelt pro Frame die Instanzen aus dem ECS
  (MeshComponent, WorldTransform, Bounds, Skinning-Ausschluss), verwaltet den BLAS-Cache pro
  Mesh-Asset und die Hintergrund-Jobs. Grund: `MeshComponent` liegt im Addon (Befund 6), der
  Kern darf es nicht kennen; `MeshSceneQueries` liegt aus demselben Grund dort.

## Stand der Pakete

| Paket | Stand |
|---|---|
| 0 Vorprüfung | erledigt (2026-11-25), Test siehe unten |
| 1 BVH auf der CPU | erledigt (2026-11-25), siehe unten |
| 2 Trace-Kern | erledigt und im Editor abgenommen (2026-11-25, DX11 und Vulkan); Empfehlung: Paket 3 bauen |
| 3 Radiance-Cache | erledigt und im Editor abgenommen (2026-11-26, DX11 und Vulkan); Empfehlung: Paket 4 bauen |
| 4 Resolve und Anbindung | gebaut und gemessen (2026-11-26, DX11 und Vulkan), Abnahme im Editor offen |
| 5 Abstimmung | Final Gather gebaut und gemessen (2026-11-28, DX11 und Vulkan), Abnahme im Editor offen; übrige Abstimmung offen |

### Paket 0 (2026-11-25)

- Neu: `tests/test_gi.cpp` (Suite „GI“), eingetragen in `CMakeLists.txt` (`krom_tests`) und
  `tests/main.cpp`. Kein Engine-Code geändert.
- Testlauf 2026-11-25, `krom_tests` x64-Debug: „ALL TESTS PASSED“, 23 Suiten. Suite „GI“:
  WARP-Lauf 145 Prüfungen grün (jeder der 37 Schlüssel genau einmal, Zähler korrekt), Vulkan
  übersetzt mit DXC, `OpAtomicCompareExchange` und `OpAtomicIAdd` im SPIR-V.
- Nicht geprüft: Ausführung unter Vulkan auf echter GPU (Paket 2), Editor-Start (kein
  Engine-Code geändert).

### Paket 1 (2026-11-25, `feature/gi-bvh`, abgezweigt von `feature/gi-vorpruefung`)

Neu:

- `include/collision/MeshBvh.hpp`, `src/collision/MeshBvh.cpp` (in `engine_core`): BLAS pro
  Submesh, Binned SAH mit 12 Bins, Blätter mit höchstens 4 Dreiecken, Dreiecke in
  Blattreihenfolge. `BvhNode` 32 Byte (min, `a`, max, `count`; `count == 0` = innerer Knoten,
  rechtes Kind = `a + 1`), `BvhTriangle` 48 Byte (drei Positionen, im freien Wort hinter `v0`
  der Index des Quelldreiecks). Traversierung `BvhTraverseClosest`/`BvhTraverseAny` über
  gepackte Arrays mit Offsets – genau die Form, die Paket 2 in HLSL braucht.
- `include/collision/SceneBvh.hpp`, `src/collision/SceneBvh.cpp` (in `engine_core`): TLAS,
  Instanztabelle `GpuBvhInstance` (144 Byte), BLAS-Pool, Änderungsliste, Versionsnummern,
  `TraceClosest`/`TraceAny`. Kein ECS.
- `addons/mesh_renderer/MeshSceneBvh.{hpp,cpp}`: sammelt die Instanzen aus dem ECS, BLAS-Cache
  pro (Mesh-Handle, Submesh, `geometryRevision`), Aufbau über das Job-System.
- `tests/test_gi.cpp`: 12 neue Tests (Suite „GI“), `krom_tests --gi` führt nur diese Suite aus.
- `SceneQueries::Raycast` ist unverändert; die exakte Variante ist `SceneBvh::TraceClosest`.
- Kein Schreiben in `.kmesh`. Niemand ruft `MeshSceneBvh::Update` bisher auf: ohne GI kostet
  das nichts.

Entscheidungen:

- **Ort:** BLAS/TLAS/Traversierung im Kern (`include/collision`), wie vorgeschlagen. Das
  Einsammeln aus dem ECS liegt in `addons/mesh_renderer`, weil `MeshComponent` dort definiert
  ist (Befund 6) – wie `MeshSceneQueries`.
- **TLAS-Blätter mit genau einer Instanz** (`a` = Instanzindex, `count = 1`). Spart auf der GPU
  eine Indirektion, TLAS hat immer `2N - 1` Knoten.
- **Instanz-AABB** = BLAS-Wurzelbox durch die Welt-Matrix (Arvo), pro Submesh. Enger als
  `BoundsComponent` (die gilt für das ganze Mesh). Änderungen erkennt die TLAS über
  `TransformComponent::worldVersion` (wie Befund 9): gleiche Version = unverändert ohne
  Matrixvergleich; neue Version = Matrix vergleichen (nur echte Bewegung zählt). Ohne
  `TransformComponent` wird jedes Update die Matrix verglichen.
- **Schwellen** als Konstanten in `SceneBvh`: Refit bis 10 % bewegte Instanzen
  (`kRefitMaxMovedFraction`), Neubau wenn die SAH-Kosten nach Refit 1,3-mal so hoch wie nach dem
  letzten Neubau sind (`kRefitMaxSahGrowth`) oder nach 240 Refits in Folge (`kRefitMaxCount`).
  Kommen oder gehen Instanzen, oder wechselt die BLAS einer Instanz: immer Neubau.
- **Ruhend-Bit** (`kSceneBvhInstanceResting`) nach 30 unbewegten Updates (`kRestingFrames`),
  automatisch, keine Komponente, keine Serialisierung (Befund 10). Wechselt das Bit, steigt
  `Version()` einmal (die Instanztabelle hat sich geändert). Eine neue Szene ist deshalb nach
  30 Frames einmal „geändert“, danach still.
- **Versionen:** `Version()` steigt bei jeder Änderung an TLAS oder Instanztabelle (Bewegung,
  Kommen/Gehen, Ruhend-Bit, Material-Kennung). `BlasPoolVersion()` steigt nur, wenn die
  gepackten BLAS-Arrays sich ändern (neues Mesh, Verdichtung).
- **BLAS-Pool:** jede BLAS liegt einmal im gemeinsamen Array, egal wie viele Instanzen sie
  nutzen. Wird eine BLAS nicht mehr gebraucht, bleibt ihr Bereich zunächst als Loch liegen;
  ist mehr als die Hälfte ungenutzt (`kBlasPoolMaxWaste`), wird verdichtet (beide Versionen
  steigen). Abweichung vom Auftrag Paket 2 („Löcher dürfen liegen bleiben“): Verdichten ist
  schon drin, weil es auf der CPU fast nichts kostet.
- **Änderungsliste:** `Moved` (Transform oder Geometrie der Instanz geändert), `Added`,
  `Removed`, jeweils mit alter und neuer Welt-AABB (ungültig = `min > max`).
- **Traversierung:** ein gemeinsamer Stack mit 32 Einträgen (`kBvhTraversalStackSize`) für
  TLAS und BLAS: die BLAS-Schleife eines Blatts nutzt die Einträge oberhalb der TLAS-Einträge.
  Näheres Kind zuerst. Ist der Stack voll, wird der fernere Teilbaum übersprungen und
  `stackOverflows` gezählt (kein undefiniertes Verhalten). In allen Tests: 0 Überläufe,
  höchste Tiefe 12.
- **Dreiecke:** beidseitig (kein Backface-Culling). Entartete Dreiecke (Fläche 0, NaN/Inf,
  Index außerhalb) werden beim Aufbau verworfen und gezählt; Treffer melden den Index im
  Quell-Indexbuffer. Die Treffer-Normale ist die geometrische Welt-Normale in
  Wicklungsrichtung (nicht zum Strahl gedreht), aus den in den Weltraum transformierten
  Ecken – stimmt auch bei Spiegelung.
- **Ausgeschlossen:** Entities mit `SkinComponent` oder Meshes mit `HasSkinning()`, inaktive
  und unsichtbare Meshes (gleiche Regel wie die Mesh-Extraktion), Assets, die nicht `Loaded`
  sind.
- **Job-System:** BLAS werden mit `JobPriority::Background` gebaut, auf Kopien der Positionen
  und Indizes (das Asset darf sich derweil ändern). Fertige Ergebnisse holt `Update()` ab; bis
  dahin fehlt die Instanz. Ohne Job-System wird sofort gebaut. Keine Device-Aufrufe in Jobs.
  Unbenutzte BLAS fliegen nach 600 Updates aus dem Cache (`kBlasEvictAfterUpdates`).

Messwerte (`krom_tests --gi`, x64-Release = RelWithDebInfo `/O2`, AMD Ryzen 5 2600, ein
Kern; Debug ist etwa zehnmal langsamer):

| Messung | Wert |
|---|---|
| BLAS Drache (`assets/Dragon/drache.glb`) | 592 Dreiecke, 401 Knoten, 201 Blätter, Tiefe 11, **0,39 ms** |
| BLAS dichte Kugel 120 × 240 (Ersatz, weil der Drache sehr grob ist) | 57 352 Dreiecke (248 entartete an den Polen verworfen), 34 475 Knoten, Tiefe 19, **41,8 ms** |
| CPU-Strahlen/s Drache | nächster Treffer **3,6 Mio.**, Any-Hit 4,6 Mio.; 8,4 Knoten und 3,5 Dreieckstests pro Strahl |
| CPU-Strahlen/s Kugel | nächster Treffer **2,2 Mio.**, Any-Hit 2,6 Mio.; 16,1 Knoten und 3,9 Dreieckstests pro Strahl |
| TLAS 1 000 Instanzen | erster Aufbau 0,65 ms, Neubau **0,38 ms**, Refit bei 1 % bewegt **0,05 ms** (ganzes Update 0,07 ms), unveränderte Szene 0,02 ms |
| TLAS 10 000 Instanzen | erster Aufbau 8,0 ms, Neubau **5,3 ms**, Refit bei 1 % bewegt **0,25 ms** (ganzes Update 0,73 ms), unveränderte Szene 0,26 ms |
| Höchste Stack-Tiefe | 12 von 32, keine Überläufe |

Einordnung: Refit und „nichts geändert“ sind pro Frame vernachlässigbar. Ein TLAS-Neubau bei
10 000 Instanzen (5 ms) fällt nur an, wenn Instanzen kommen/gehen oder mehr als 10 % sich
bewegen; das ist ein einzelner Ruckler, kein Dauerzustand. Falls das in Paket 2/3 stört: den
Neubau in einen Job verlagern (die alte TLAS bleibt bis dahin gültig) oder ein billigeres
Verfahren (Morton-Sortierung) für die TLAS nehmen. Der Aufbau liegt bei etwa 2 Mio.
Instanzen bzw. 1,4 Mio. Dreiecken pro Sekunde und Kern.

Prüfung (2026-11-25):

- `krom_tests` x64-Debug: „ALL TESTS PASSED“, 23 Suiten, davon „GI“ 14/14 (2 aus Paket 0,
  12 neu). `krom_tests --gi` auch in x64-Release grün.
- Gesamter x64-Debug-Build (Editor DX11 und Vulkan, Runtimes, Beispiele) ohne Fehler; nur
  bekannte Warnungen in Dateien, die dieses Paket nicht anfasst.
- Editor-Start: `krom_editor_loading_tests_dx11` und `krom_editor_loading_tests` (Vulkan)
  laufen durch („editor loop completed without crash“, Exit 0).
- Nicht geprüft: Editor von Hand gestartet; da noch niemand `MeshSceneBvh` aufruft, ändert
  sich am laufenden Editor nichts.

Offen für Paket 2:

- Wer `MeshSceneBvh::Update` aufruft (das GI-Addon, nach `TransformSystem`/`BoundsSystem`)
  und welches Job-System es bekommt (Erinnerung: der Job-Pool gehört den Hosts).
- Material-Kennung ist der `MaterialHandle`-Wert so, wie die Extraktion ihn wählt; Registry-
  oder Runtime-Raum wird erst in Paket 3 (Albedo pro Material) relevant.
- Upload: `Version()` für TLAS-Knoten + Instanzen, `BlasPoolVersion()` für BLAS-Knoten +
  Dreiecke.

### Paket 2 (2026-11-25, `feature/gi-trace`, abgezweigt von `feature/gi-bvh`)

Neu:

- `shaders/surface_cache_trace.hlsl`: Traversierung als HLSL-Baustein, `TraceClosest` und
  `TraceAny`, Zeile für Zeile nach `SceneBvh`/`BvhTraverse*` (Paket 1). Ein Stack mit
  32 Einträgen für TLAS und BLAS, Überlauf wird gezählt. **Eigene Datei statt eingebettetem
  String**, weil Paket 3 sie wieder einbindet und der WARP-Test sie direkt nutzt; eingebettete
  Compute-Shader dürfen schon heute aus `shaders/` einbinden (`ForwardPlusLighting.cpp:52`).
- `addons/surface_cache/` (`engine_surface_cache`): `SurfaceCacheTypes.hpp`,
  `SurfaceCachePass.{hpp,cpp}` (Compute-Kernel, Overlay, Passes), `SurfaceCacheFeature.{hpp,cpp}`
  (Extraktion, Upload, Messmodus, GPU/CPU-Prüfung).
- Editor: Einstellungen → Viewport, unter der Probe-Debug-Ansicht: „Surface Cache GI (Test)“,
  Debug-Ansicht (Normale, Distanz, Farbe pro Instanz, besuchte Knoten), Überblenden,
  Knöpfe „Messen“ und „GPU gegen CPU prüfen“, Statuszeile. Nicht gespeichert, Standard aus.
  `KromEditorAppConfig::enableSurfaceCache` (in `editor_main.cpp` an = registriert, aber aus).
  Texte in `locales/de.json` und `en.json`.
- `krom_editor_loading_tests[_dx11] --gi-bench <Projekt> [Bildordner]`: automatischer Messlauf
  (siehe unten).
- `SceneBvh::GeometryVersion()` (Paket-1-Code): zählt nur echte Geometrieänderungen; das
  Ruhend-Bit hatte die GPU/CPU-Prüfung sonst als „Szene geändert“ verworfen.

Aufbau:

- Extraktion (Hauptthread, nur Ansichten mit `enableDepthPrepass`, also Szene und Spiel,
  keine Vorschauen): `MeshSceneBvh` pro Welt, Upload nur bei geänderten Versionen
  (`BlasPoolVersion` → BLAS-Knoten und Dreiecke; `Version` → TLAS und Instanzen). Puffer wachsen
  mit 50 % Reserve; bei unbewegter Szene kein Upload pro Frame (Statuszeile „Uploads“).
- Passes: Compute in `BeforeOpaque` (Debug-Trace der Ansicht, im Messmodus 14 Mess-Passes,
  ggf. Prüfung), Overlay in `AfterPostProcess` auf das fertige Bild (wie die Editor-Gizmos).
  Ergebnisse in Structured Buffern (Befund 2: Vulkan kann keine UAV-Texturen); die
  Compute-Passes schreiben eine Kette 1×1-Platzhalter, die das Overlay liest, sonst würde der
  RenderGraph sie wegkürzen.
- Bindungen ohne Änderung am Bindungsmodell: Buffer-SRV 0–3 (Szene), 4 (Overlay), UAV 0–3,
  `PerFrame` b0 (Kamera), `PerPass` b3 (Dispatch-Konstanten, eigener Ring aus 96 Puffern).
- Aus: Extraktion gibt alle Shader, Pipelines und Puffer frei, keine Passes im Graph
  (`GetStructureRevision` 0). Es bleibt ein Frame-Daten-Eintrag pro Ansicht.

Prüfung GPU gegen CPU:

- `krom_tests --gi`: Trace-Kernel auf WARP gegen `SceneBvh` (512 Strahlen, Drehung,
  ungleichmäßige und gespiegelte Skalierung, gekürzte Strahlen): 0 Abweichungen bei nächstem
  Treffer und Any-Hit. Shader übersetzen über FXC und DXC.
- Echte GPU (GTX 1660), DX11 und Vulkan: 256 Kamerastrahlen, 0 Abweichungen, größte
  Distanzdifferenz 0,00003 m; nach Bewegen, Drehen, Skalieren einer Instanz, Entfernen eines
  Meshes und Hinzufügen eines Prefabs erneut 0 Abweichungen (Upload folgt der Änderung).
- Deckungsgleichheit: Bilder des Viewports mit 0 %, 50 % und 100 % Überblendung (Normale,
  Instanzfarbe, Knoten, Distanz) für Hubschrauber- und Drachen-Szene angesehen; die Ansicht
  liegt pixelgenau auf dem Bild.

Messwerte (GTX 1660, x64-Release, Editor mit 1920×1080-Fenster, je 200 Frames nach 30 Frames
Anlauf, GPU-Zeit des RenderGraph-Passes über `GpuPassProfiler`). Strahlen pro Frame bei
Sekundärstrahlen = Primärtreffer (nur dort startet ein Strahl). Szene „car“: DemoProject,
42 Instanzen, 108 645 Dreiecke. Szene „Drachen“: 64 Drachen-Prefabs im 26-m-Raster, übrige
Meshes ausgeblendet, 256 Instanzen (4 Submeshes je Drache), 423 424 Dreiecke.

Strahlen pro Millisekunde, 1920×1080:

| Szene, Backend | primär | diffus ∞ | diffus 15 m | diffus 5 m | Verdeckung ∞ | 15 m | 5 m |
|---|---|---|---|---|---|---|---|
| car, DX11 | 1 420 k | 384 k | 519 k | 554 k | 451 k | 585 k | 689 k |
| car, Vulkan | 1 708 k | 523 k | 599 k | 693 k | 577 k | 743 k | 986 k |
| Drachen, DX11 | 609 k | 87 k | 128 k | 136 k | 99 k | 136 k | 146 k |
| Drachen, Vulkan | 1 018 k | 143 k | 206 k | 239 k | 161 k | 224 k | 254 k |

Dazu GPU-Zeit in ms (1920×1080 / 960×540):

| Szene, Backend | primär | diffus ∞ | diffus 15 m | diffus 5 m | Verdeckung ∞ | 15 m | 5 m |
|---|---|---|---|---|---|---|---|
| car, DX11 (767 k / 192 k Sek.-Strahlen) | 1,46 / 0,54 | 2,00 / 0,68 | 1,48 / 0,71 | 1,38 / 0,69 | 1,70 / 0,56 | 1,31 / 0,66 | 1,11 / 0,46 |
| car, Vulkan | 1,21 / 0,58 | 1,47 / 0,52 | 1,28 / 0,52 | 1,11 / 0,63 | 1,33 / 0,41 | 1,03 / 0,48 | 0,78 / 0,40 |
| Drachen, DX11 (324 k / 81 k Sek.-Strahlen) | 3,41 / 1,19 | 3,73 / 1,09 | 2,52 / 0,84 | 2,38 / 0,72 | 3,27 / 1,06 | 2,38 / 0,91 | 2,22 / 0,72 |
| Drachen, Vulkan | 2,04 / 0,69 | 2,27 / 0,71 | 1,57 / 0,51 | 1,36 / 0,46 | 2,01 / 0,62 | 1,45 / 0,47 | 1,27 / 0,42 |

Höchste Stack-Tiefe 16 (car) bzw. 15 (Drachen) von 32, keine Überläufe. Trefferquote der
Primärstrahlen: car 37 %, Drachen 15,6 % (viel Himmel); diffuse Strahlen treffen in car 7,4 %
(offener Himmel über dem Boden), bei den Drachen 15,6 %.

Hinweise zur Genauigkeit: Die Halbauflösung hat einen festen Sockel von etwa 0,3–0,4 ms pro
Pass (Barrieren und Leerlauf zwischen abhängigen Dispatches); ihre Strahlen/ms sind deshalb
zu niedrig und für die Hochrechnung nicht geeignet. Die Werte sind Mittel der geglätteten
Profiler-Zeiten; ein zweiter Lauf schwankt um einige Prozent (car Vulkan primär: 1,02 ms im
Debug-Lauf mit Validierung, 1,21 ms in Release mit Bildaufnahmen davor).

Einschätzung: Wie viele diffuse Strahlen passen in 2 ms auf der 1660?

- Offene Szene wie „car“: Vulkan 1,0–1,4 Mio. (unbegrenzt bis 5 m), DX11 0,8–1,1 Mio.
- Dichte Szene wie „Drachen“ (viele sich überlappende Instanz-Boxen): Vulkan 0,3–0,5 Mio.,
  DX11 0,2–0,3 Mio.
- Für den Cache heißt das: ein festes Budget von 128 k–256 k diffusen Strahlen pro Frame
  passt auch im ungünstigen Fall (DX11, dichte Szene) in etwa 1–2 ms; 1 Strahl pro Pixel in
  halber Auflösung (≈ 520 k) nur unter Vulkan in offenen Szenen. Kürzen auf 15 m spart 25–35 %,
  auf 5 m 30–45 %. Vulkan ist durchgehend 1,3–1,7-mal schneller als DX11 (DXC gegenüber FXC).
- **Empfehlung: Paket 3 bauen**, mit einem Strahlenbudget pro Frame (Start: 128 k, Regler)
  statt fester Strahlen pro Pixel, Strahllänge 15 m mit Probe/IBL-Rest.

Wirksamste Maßnahmen, falls nötig (nicht umgesetzt):

1. **Eine BLAS pro Mesh statt pro Submesh** (Materialkennung pro Dreieck): Der Drache besteht
   aus 4 Submeshes mit fast gleichen Boxen, also 4 überlappende TLAS-Blätter pro Objekt; das
   verdoppelt ungefähr die Arbeit pro Sekundärstrahl in dichten Szenen.
2. **Breitere Knoten (BVH4) mit komprimierten Boxen**: weniger Stack-Arbeit und
   Speicherzugriffe pro Strahl; typischer Gewinn 1,5–2× bei inkohärenten Strahlen.
3. **Kürzere Strahlen** (schon gemessen: 15 m spart 25–35 %) und Kohärenz durch Sortieren der
   Cache-Strahlen nach Richtung.

Offen / Auffälligkeiten:

- Behoben (gleicher Branch, `src/renderer/FrameExecutionStage.cpp`): Die Vulkan-Validierung
  meldete `VUID-vkQueueSubmit-pSignalSemaphores-00067`. Erzeuger einer Queue-Abhängigkeit
  signalisierten jeden Frame ihr Semaphor (`exportsQueueSignal`), obwohl auf dem Fence-Weg
  niemand darauf wartet. Jetzt wird nur noch signalisiert, wenn eine andere Submission wartet.
  Der GI-Messlauf mit Prefab-Instanziierung läuft unter Validierung ohne Meldung.
- Behoben nach der Abnahme im Editor: `MeshSceneBvh` nahm die Editor-Gizmos (Licht- und
  Kamerasymbole, Transform-Pfeile) mit in die BVH. Sie skalieren jeden Frame mit dem
  Kameraabstand, dadurch änderte sich die BVH ständig (Statuszeile: Version und Uploads stiegen
  jeden Frame). Jetzt sind alle Editor-Layer ausgeschlossen (`MeshSceneBvh::kExcludedLayers`);
  der Messlauf prüft, dass eine ruhende Szene keinen Upload auslöst. Die GPU-Zeiten oben sind
  davon nicht betroffen (Uploads laufen außerhalb der gemessenen Passes).
- Upload unter Vulkan geht über `ImmediateSubmit` mit `vkQueueWaitIdle`: bei jeder Bewegung
  ein kurzer Stillstand. Bei unbewegter Szene kein Upload. Für Paket 3 Upload über
  Staging-Ring im Frame erwägen.
- Freie Bereiche im BLAS-Pool werden ab 50 % Verschnitt verdichtet (Paket 1).
- Die Runtime (`KromWrapper`) registriert das Addon nicht; nur der Editor. (Erledigt 2026-12-09, siehe „GI im exportierten Spiel“.)
- Messlauf neu ausführen:
  `krom_editor_loading_tests_dx11.exe --gi-bench <abs. Pfad>\krom-project.json [Bildordner]`,
  `KROM_PERF_SCENE=<Szene>`, `KROM_GI_BENCH_DRAGONS=64`, `KROM_GI_BENCH_SPACING=26`.

### Paket 3 (2026-11-25, `feature/gi-cache`, abgezweigt von `feature/gi-trace`)

Neu:

- `shaders/surface_cache_common.hlsl`: PerFrame-Block (gleiches Layout wie `pbr_lit.ps.hlsl`),
  Dispatch-Konstanten `SurfaceCacheParams` (b3), Hash-Grid (Schlüssel, Suche, Stufe nach
  Kameradistanz) und das Fernfeld `ScFarFieldIrradiance` (lokale Probes per SH aus t19, sonst
  IBL-Irradiance aus t5, ohne IBL die Umgebungsfarbe × π).
- `shaders/surface_cache_update.hlsl`: die Kernel des Caches, je einer pro `SC_KERNEL_*`
  (Begin, Register, Trace, Resolve, Age, Material), eingebettet über
  `kCacheKernelHlsl` (`SurfaceCachePass.cpp`).
- `shaders/shadow_csm_lookup.hlsl`: Kaskadenwahl und Ausblendung (`ChooseCascadeIndexFromViewDepth`,
  `KromShadowDistanceFade`), aus `pbr_lit.ps.hlsl` und `pbr_forward_plus.ps.hlsl` herausgezogen
  (beide Fassungen waren zeichengleich, beide binden jetzt die Datei ein). Mit
  `KROM_SHADOW_CSM_LOAD` zusätzlich `KromCsmVisibilityLoad`: Sonnenschatten ohne Ableitungen
  und ohne Sampler (Shadow Map per `Load`, ein bilinearer Vergleich, fester Zusatz-Bias von
  1,5 Texel Normalen-Versatz und doppeltem Tiefen-Bias).
- `ShaderBindingModel.hpp`: Sampler-Range auch für Compute sichtbar (Befund 11, eine Zeile).
- `addons/surface_cache`: Hash-Grid pro Welt (`SurfaceCacheGrid`), Materialtabelle
  (`SurfaceCacheMaterialTable`), drei neue Passes, Zähler-Readback, Messlauf für den Cache,
  `RequestSurfaceCacheReset`, `SurfaceCacheLastCounters`.
- Editor (Einstellungen → Viewport, unter „Surface Cache GI (Test)“): Debug-Ansichten
  „Cache: Zellen“, „Cache: Irradiance“, „Cache: Samples“; Regler Strahlen pro Frame
  (Tausend, Start 128), Strahllänge (15 m), Zellgröße (0,5 m), Verlauf (256 Samples); Knopf
  „Cache leeren“; zweite Statuszeile mit belegten/sichtbaren Zellen, Strahlen, Änderung pro
  Frame, Anmeldungen ohne Platz. Nicht gespeichert.
- Tests: `krom_tests --gi` zwei Furnace-Tests auf WARP (siehe Prüfung), Kernel-Übersetzung für
  FXC und DXC; `--gi-bench` misst zusätzlich den Cache, vergleicht Kaskaden mit
  Verdeckungsstrahlen und prüft, dass Ausschalten alles freigibt.

Ablauf pro Frame (Phase `AfterDepthPrepass`, drei RenderGraph-Passes, danach wie bisher
Debug-Trace, Messpasses, Prüfung):

1. `SurfaceCacheRegister`: neue oder geänderte Materialien mitteln (höchstens 64 pro Frame),
   Zähler sichern und leeren, dann je 4 × 4 Pixel ein Kamerastrahl auf ein pro Frame
   wechselndes Pixel. Der Treffer meldet seine Zelle an (`InterlockedCompareExchange` auf den
   Schlüssel, `InterlockedExchange` auf den Frame); wer die Zelle als Erster in diesem Frame
   sieht, hängt sie an die Liste der sichtbaren Zellen und schreibt Position und Normale. Neue
   Zellen starten mit dem Fernfeld (Probe/IBL, Befund 13) und dem Gewicht 4.
2. `SurfaceCacheRayTrace`: `min(Budget, sichtbare Zellen × 32)` Kosinus-Strahlen aus den
   Zellen, gekürzt auf 15 m. Gibt es mehr Zellen als Strahlen, kommt jedes Frame ein anderer
   Teil der Zellen dran. Am Treffer: `Emission + Albedo / π × (Direkt + Cache der Trefferzelle)`;
   Direkt = jede gerichtete Lichtquelle (Kaskaden, außerhalb ein Verdeckungsstrahl) plus eine
   zufällig gewählte lokale Lichtquelle mit Verdeckungsstrahl (gewichtet mit der Anzahl);
   fehlt die Trefferzelle, das Fernfeld. Fehlschuss oder Ende bei 15 m: Fernfeld in
   Strahlrichtung / π. Summen als Festkomma-Atomics pro Zelle.
3. `SurfaceCacheResolve`: pro sichtbarer Zelle Mittelwert der Strahlen dieses Frames ×π,
   gleitend eingemischt mit Gewicht `n / min(Gewicht + n, Verlauf)`. Danach „Age“ über alle
   Plätze: Zellen ohne Anmeldung seit 300 Frames werden frei; Zellen in geänderten Bereichen
   (Änderungsliste aus Paket 1, alte und neue Box, vergrößert) fallen auf Gewicht 2 zurück und
   schwingen schnell neu ein. Alle 16 Frames (im Messlauf alle 4) werden die Zähler kopiert.

Entscheidungen und Abweichungen:

- **Phase `AfterDepthPrepass` statt `BeforeOpaque`.** Die Passes von `BeforeOpaque` stehen im
  Rezept vor dem Shadow-Pass (`StandardFramePipeline.hpp`, `BuildRecipe`); ein Lesen der Shadow
  Map dort ergab einen Zyklus im RenderGraph. In `AfterDepthPrepass` ist sie geschrieben (wie in
  Befund 5 empfohlen). Ein Depth-Prepass wird dadurch nicht erzwungen (keine Opaque-Eingabe).
- **Der Cache speichert nur indirekte Irradiance.** Das direkte Licht einer Zelle rechnet in
  Paket 4 weiterhin der PBR-Shader. Deshalb ist die Irradiance-Ansicht in offenen Szenen fast
  gleichförmig (überwiegend schwacher Himmel; car: IBL-Intensität 0,05) und an Wänden neben
  besonntem Boden heller. Mehrfachreflexion entsteht über die Cache-Abfrage am Treffpunkt
  (Wert des Vorframes).
- **Anmelden über eigene Primärstrahlen** in 1/16 der Auflösung statt über die Tiefe (wie
  vorgeschlagen): exakte Normale, kein Prepass nötig.
- **Lichter aus `PerFrame.lights[7]`**, nicht aus dem LightBuffer (der existiert nur mit
  Forward+). Mehr als 7 Lichter fehlen im Cache.
- **Schlüssel:** Startplatz aus einem Hash, gespeichert wird ein zweiter 32-Bit-Hash (nie 0);
  Kollisionen zweier Zellen mit gleichem Startplatz und gleichem Zweithash werden in Kauf
  genommen. Normale auf 6 Achsenrichtungen quantisiert. 2^18 Plätze, 16 Sondierschritte,
  15 MB pro Welt (Schlüssel, zwei uint4, Frame, Akkumulator, Liste). Freigegebene Plätze
  unterbrechen Sondierketten; dahinter liegende Zellen werden neu angemeldet (Startwert) oder
  altern aus. Bisher in keinem Lauf eine Anmeldung ohne Platz.
- **Zellgröße:** 0,5 m bis 8 m Kameraabstand, danach Verdopplung je Verdopplung des
  Abstands (Stufe im Schlüssel). Die Demo-Szenen haben damit nur 570–890 sichtbare Zellen;
  ein Budget von 128 k wird nie erreicht (höchstens 32 Strahlen pro Zelle und Frame).
- **Materialtabelle:** Die hochgeladene Instanztabelle trägt statt des Material-Handles den
  Index in die Tabelle (`GpuBvhInstance::materialId`, nur in der GPU-Kopie);
  `albedo`/`emission` in `GpuBvhInstance` bleiben ungenutzt. Die Werte kommen aus dem
  `MaterialSystem` des Frames (Runtime-Handles wie in der Extraktion, Erinnerung
  „Material-Handle-Räume“): `baseColorFactor` × Mittel der Albedo-Textur, `emissiveFactor` ×
  Mittel der Emissions-Textur (Mip mit höchstens 8 × 8 Texeln per `Load`). Abweichung von
  Befund 7: nicht über `MaterialAsset::WithGraphTextures()` (Asset-Seite, anderer
  Handle-Raum); Graph-Materialien bekommen damit nur Faktor und ggf. Albedo-Slot.
  Neuberechnung bei neuer Revision.
- **Verlauf über ein Sample-Gewicht** (Standard 256, Regler), nicht über Frames: gleich
  starkes Rauschen unabhängig vom Budget. 256 gibt ein Rauschniveau von 1,2–2,9 %
  Änderung pro Frame bei Einschwingen in etwa 8 Frames; 1024 senkt es auf 0,7 % bei etwa
  30 Frames (Tabelle unten).
- Nicht umgesetzt: eine BLAS pro Mesh (das Budget passt, Paket 2) und Upload über einen
  Staging-Ring. Änderungsboxen gehen über einen `FrameRingBuffer`.
- Messlauf: `--gi-bench` speichert jetzt die Szenen und `editor.settings` des Projekts vor dem
  Lauf und schreibt sie danach zurück. Vorher hat der Editor beim Szenenwechsel und beim
  Schließen die Testbearbeitungen (Drachen, verschobene und gelöschte Meshes) in `car.json`
  bzw. die geöffnete Szene gespeichert.

Prüfung:

- Furnace auf WARP (`krom_tests --gi`): geschlossene Box, Albedo 0,5, Emission 1, erwartet
  E = 2π = 6,2832 in jeder Zelle. 16 Strahlen pro Zelle: 768 Zellen, Mittel 6,271, Spanne
  6,149–6,279, 60 Frames vorher 6,261 (noch leicht steigend, die Kamera dreht durch sechs
  Richtungen). 256 Strahlen für alle 768 Zellen (Verlauf 8): Mittel 6,280, Spanne
  6,188–6,280.
- Kaskaden gegen Verdeckungsstrahlen (Messlauf, Sonnenschatten am Treffpunkt): mittlere
  Irradiance gleich bis auf 0,0–0,9 %; besonnter Anteil der beleuchteten Treffer car
  0,73/0,72, Room 0 0,76/0,74, 64 Drachen aus 140 m Abstand 0,82/0,75 (grobe ferne Kaskaden
  verlieren feine Selbstverschattung, wie im PBR-Shader).
- Ausschalten gibt alles frei (Messlauf: keine Welt, keine Programme, kein Puffer).
- Bildvergleich DX11/Vulkan (Zellen, Irradiance, Samples): gleich.
- `krom_tests` x64-Debug: „ALL TESTS PASSED“, Suite „GI“ 18/18. Gesamter x64-Debug-Build ohne
  Fehler (nur bekannte Warnungen in nicht berührten Zeilen). `krom_editor_loading_tests_dx11`
  und `krom_editor_loading_tests` (Vulkan, `KROM_VALIDATION=1`): „editor loop completed without
  crash“; `--gi-bench` unter Vulkan-Validierung ohne Meldung. Nach allen Messläufen keine
  Änderung unter `projects/`.
- Im Editor vom Nutzer abgenommen (2026-11-26, Release-Editor). In der Samples-Ansicht zeigen sich beim Bewegen kurz frische Zellen (Wechsel der Zellstufe, neu sichtbare Flächen); sie sind nach etwa 8 Frames voll.

Messwerte (GTX 1660, x64-Release, Editor 1920×1080, GPU-Zeit der RenderGraph-Passes, Mittel
über 200 Frames nach 30 Frames Anlauf; Budget 128 k, Strahllänge 15 m, Verlauf 256):

| Szene, Backend | Register | Trace | Resolve + Age | Summe | sichtbare / belegte Zellen | Strahlen | Rauschen | eingeschwungen |
|---|---|---|---|---|---|---|---|---|
| car, DX11 | 0,33 | 0,40 | 0,02 | **0,76 ms** | 571 / 702 | 18 272 | 1,16 % | Frame 8 |
| car, Vulkan | 0,40 | 0,25 | 0,02 | **0,67 ms** | 571 / 702 | 18 272 | 1,18 % | Frame 8 |
| 64 Drachen, DX11 | 0,23 | 0,61 | 0,03 | **0,87 ms** | 834 / 1 422 | 26 688 | 1,46 % | Frame 12 |
| 64 Drachen, Vulkan | 0,29 | 0,34 | 0,02 | **0,65 ms** | 834 / 1 422 | 26 688 | 1,46 % | Frame 12 |
| Room 0, DX11 | 0,19 | 0,51 | 0,02 | **0,73 ms** | 892 / 1 017 | 28 544 | 2,89 % | Frame 8 |
| Room 0, Vulkan | 0,28 | 0,26 | 0,02 | **0,56 ms** | 893 / 1 017 | 28 576 | 2,88 % | Frame 8 |
| Room 0, DX11, Verlauf 1024 | 0,19 | 0,50 | 0,02 | 0,71 ms | 892 / 1 017 | 28 544 | 0,74 % | Frame 32 |
| Room 0, Vulkan, Verlauf 1024 | 0,28 | 0,26 | 0,02 | 0,56 ms | 893 / 1 017 | 28 576 | 0,74 % | Frame 28 |

Rauschen = Median der mittleren relativen Änderung pro Frame in der zweiten Hälfte des Laufs;
eingeschwungen = erster Frame nach dem Leeren, ab dem die Änderung unter dem 1,5-Fachen davon
bleibt (Zähler alle 4 Frames gelesen). Register enthält ca. 125 000 Primärstrahlen
(1920 × 1040 / 16) und die Materialmittelung (nur am Anfang).

Einordnung: Mit 0,6–0,9 ms liegt der Cache gut unter den 2 ms aus Paket 2. Der Trace-Pass ist
für 18–28 k Strahlen teuer (DX11 0,4–0,6 ms): er startet immer `Budget / 64` Gruppen, von denen
die meisten sofort enden, und jeder Treffer kostet Sonnen- und Cache-Abfrage. Die
Anmeldung ist bei 1/16 der Pixel ein fester Sockel von 0,2–0,4 ms.

Offen / für Paket 4 und 5:

- Zellen außerhalb des Bildes werden nicht aufgefrischt; Strahlen, die dort treffen, nehmen
  den letzten Wert oder das Fernfeld. Abhilfe in Paket 5: Zellen auch an Treffpunkten anmelden
  (wie SHaRC), mit eigener Liste für den nächsten Frame.
- Dispatch-Größe des Trace-Passes an die gelesene Zellzahl anpassen (spart die leeren
  Gruppen), Anmeldung bei Bedarf in 1/64 der Pixel.
- Zellgröße/Stufen-Abstand für die Demo-Szenen abstimmen (wenige, große Zellen in der Ferne).
- Neue Zelle beim Wechsel der Zellstufe mit dem Wert der alten Stufe starten statt mit Probe/IBL (falls frische Zellen nach Paket 4 sichtbar flackern).
- Mehr als 7 Lichter, Punktlicht-Schatten über die Shadow Map (heute nur Verdeckungsstrahl).
- Graph-Materialien mit prozeduraler Basisfarbe: nur der Faktor (Befund 7).
- Kollisionen des 32-Bit-Zweithashs sind möglich, aber nicht gezählt.
- Runtime (`KromWrapper`) registriert das Addon weiterhin nicht. (Erledigt 2026-12-09, siehe „GI im exportierten Spiel“.)
- Messlauf neu ausführen wie Paket 2; zusätzlich `KROM_GI_BUDGET_K=<Tausend>` und
  `KROM_GI_HISTORY=<Samples>`.

### Paket 4 (2026-11-26, `feature/gi-resolve`, abgezweigt von `feature/gi-cache`)

Zuschnitt vorher mit dem Nutzer abgestimmt (Resolve als Textur in halber Auflösung, GI ersetzt
die diffuse Probe-/IBL-Irradiance, Testschalter im Editor ohne Speichern, Normal-Maps wirken
auf das GI nicht).

Neu:

- `TexSlots::GlobalIllumination = 21`, `COUNT = 22` (Vulkan-Binding 37, Befund 3).
- `kFrameParameterSlotCount` 8 → 9, `FrameConstants` 2448 → 2464 Byte. Alle acht Plätze von
  `featureParams` waren belegt (GTAO, Probes, Shading, Kontaktschatten 3–4, Schattenfilter 5–6,
  SSR 7). Block `krom-surface-cache` auf Platz 8: Flags, Stärke, Debug-Ansicht,
  Tiefentoleranz. Alle Shader-Kopien des PerFrame-Blocks deklarieren jetzt `featureParams[9]`.
- `shaders/surface_cache_apply.hlsl`: Resolve als Fullscreen-Pixel-Pass `SurfaceCacheApply` in
  halber Auflösung (Phase `AfterDepthPrepass`, nach den Cache-Passes), Ziel
  `SurfaceCacheGI` RGBA16F, rgb = Irradiance E, a = lineare Sichttiefe (negativ: Fernfeld
  überwiegt, 0: Himmel). Opaque-Eingabe auf Slot 21, damit läuft der Depth-Prepass automatisch.
  Zweite Variante für MSAA-Tiefe (Sample 0).
  - Pro Texel: nächstes der 2 × 2 Tiefen-Pixel, Weltposition, Normale aus der Tiefe (pro Achse
    der Nachbar mit kleinerem Tiefensprung, am Bildrand der Nachbar im Bild).
  - Trilinear über die 8 Zellen der Stufe des Pixels (`ScMakeKeyAt`, aus `ScMakeKey`
    herausgezogen), für bis zu drei Normalenachsen mit Gewicht n² (Achsen unter 0,05 fallen weg).
    Zellen, deren gespeicherter Flächenpunkt (`cellB`) neben der Tangentialebene des Pixels
    liegt, zählen anteilig weniger (gegen Durchscheinen durch Wände und Böden).
  - Fehlende Zellen fallen heraus, der Rest wird normiert; unter einem Viertel Gewicht wird
    das Fernfeld (`ScFarFieldIrradiance`) eingemischt, ohne Zellen ist es ganz das Fernfeld.
- `shaders/pbr_gi.hlsl`, eingebunden in `pbr_lit.ps.hlsl` und `pbr_forward_plus.ps.hlsl`:
  `KromSampleGI` rechnet aus halber Auflösung hoch (vier Taps, bilinear × Tiefengewicht,
  Toleranz 10 % der Sichttiefe; trifft kein Tap, dann der nächste, siehe Nachtrag).
  Prüft die Texturgröße gegen die halbe Viewport-Größe: im Transparent-Pass (Weiß-Ersatz) und
  ohne Opaque-Eingabe greift GI nicht.
- Anbindung: `iblDiffuse = lerp(alt, kD · albedo · E / π, Stärke)`; ohne `KROM_IBL` ohne kD wie
  der bisherige Umgebungsterm. GI **ersetzt** Probe/IBL im diffusen Anteil (der Cache enthält
  Himmel, Probes und Mehrfachreflexion). Material-AO und GTAO-Multibounce wirken unverändert
  darauf, Clearcoat dämpft wie bisher, Specular (IBL, Probes, SSR) unverändert.
- Editor (Einstellungen → Viewport → „Surface Cache GI (Test)“): „GI: Auf Szene anwenden“
  (Standard an), „GI: Stärke“ 0–2; Debug-Ansichten „Bild: GI-Irradiance“, „Bild: indirekt
  diffus“, „Bild: GI-Abdeckung“ (grün Cache, rot Fernfeld, blau ohne GI) zeichnet der PBR-Shader
  selbst. Debug-Ansicht startet jetzt auf „Aus“. Nicht gespeichert.
- Messlauf: Zeit von `SurfaceCacheApply` und `MainOpaquePass`, zweiter Messlauf ohne GI für den
  Vergleich des Opaque-Passes, Bilder mit/ohne GI und der drei neuen Ansichten.
- Test `krom_tests --gi`, „GI resolve and upsampling“ (WARP): Boden schräg gesehen, Cache auf
  der CPU gefüllt mit E linear in x/z auf vier Zellstufen.
  - Resolve: 3120 Texel, größter Fehler 0,1 % (trilinear gibt eine lineare Funktion exakt
    wieder); Loch ohne Zellen → genau das Fernfeld (ambient · π) mit negativer Tiefe; Himmel 0.
  - Hochrechnen: 98 % der Bodenpixel nehmen GI; jedes Pixel liegt im Wertebereich seiner Taps;
    unter 3 % weichen mehr als 2 % ab (Boden in über 20 m unter flachem Winkel, wo zwei Zeilen
    halber Auflösung 1,5 m auseinanderliegen), höchstens 5,5 %.
  - Weiß-Ersatz (Transparent-Pass) und Flag aus: kein Pixel nimmt GI.

Behoben unterwegs: Normalen-Rekonstruktion am Bildrand (geklemmter Nachbar = Pixel selbst →
Nullvektor → falsche Achse → Fernfeld am linken/oberen Rand). Der WARP-Test hat es gefunden.

Prüfung:

- `krom_tests` x64-Debug: „ALL TESTS PASSED“, Suite „GI“ 19/19. Gesamter x64-Debug-Build ohne
  Fehler.
- `krom_editor_loading_tests_dx11` und `krom_editor_loading_tests` (Vulkan, `KROM_VALIDATION=1`):
  „editor loop completed without crash“. `--gi-bench` (car) unter Vulkan-Validierung im Debug
  ohne Meldung.
- `--gi-bench` x64-Release, car und Room 0, DX11 und Vulkan: alle Prüfungen grün
  (GPU = CPU, keine Uploads bei ruhender Szene, Kaskaden = Strahlen, Ausschalten gibt alles
  frei). Danach keine Änderung unter `projects/`.
- Bilder: car (offen) mit und ohne GI fast gleich, Abdeckung überall grün. Room 0 (Innenraum):
  mit GI dunkler unter Kapitellen und an den Säulen (Verdeckung im Cache statt
  gleichmäßigem IBL), Abdeckung auf allen PBR-Flächen grün; nicht grün sind nur die
  Studio-Umgebung (Himmel) und der leuchtende Würfel.
- **Offen: Abnahme im Editor durch den Nutzer** (DX11 und Vulkan, Release-Editor neu gebaut).

Messwerte (GTX 1660, x64-Release, Editor-Fenster wie Paket 3, 200 Frames nach 30 Frames
Anlauf; Budget 128 k, 15 m, Verlauf 256):

| Szene, Backend | Cache (Register + Trace + Resolve) | Apply (Resolve für Shading) | Opaque mit GI | Opaque ohne GI | Mehrkosten gesamt |
|---|---|---|---|---|---|
| car, DX11 | 0,79 ms | 0,090 ms | 1,149 ms | 1,064 ms | ≈ 0,18 ms + Cache |
| car, Vulkan | 0,68 ms | 0,088 ms | 0,950 ms | 0,904 ms | ≈ 0,13 ms + Cache |
| Room 0, DX11 | 0,75 ms | 0,145 ms | 2,573 ms | 2,394 ms | ≈ 0,32 ms + Cache |
| Room 0, Vulkan | 0,56 ms | 0,134 ms | 2,119 ms | 2,007 ms | ≈ 0,25 ms + Cache |

Einordnung: GI kostet einschließlich Cache 0,8–1,1 ms pro Frame (1180 × 720 Viewport, bei
1080p wächst nur Apply und der Opaque-Anteil mit der Pixelzahl). Der Opaque-Anteil (0,05–0,18 ms)
schwankt zwischen zwei Läufen um einige Hundertstel.

Nachtrag nach dem ersten Test im Editor (2026-11-26): Zellen an Strahltreffern

Befund des Nutzers: ein geschlossener Raum (Wände aus einem Graph-Material) blieb hell; mit
Skybox-Intensität 0 wurde er schwarz. Ursache: Der Cache kannte nur Flächen im Bild. Strahlen,
die Wände hinter der Kamera trafen, fanden keine Zelle und nahmen das Fernfeld (Skybox). Der
Punkt „Zellen außerhalb des Bildes“ aus Paket 3 wurde deshalb vorgezogen (wie SHaRC):

- Trace-Kernel: Strahlen von Zellen **im Bild** legen am Treffpunkt eine Zelle an, wenn keine
  existiert (Startwert Fernfeld, Position und Normale des Treffers), stempeln die getroffene
  Zelle mit dem Frame (bleibt am Leben, solange Strahlen aus dem Bild sie treffen) und setzen
  sie einmal pro Frame auf die neue Liste `pending` (UAV u7, `SurfaceCacheGrid::pending`).
- Neuer Kernel `SC_KERNEL_PENDING` (nach Register): hängt die Liste des Vorframes an die aktive
  Liste an, außer die Kamera hat die Zelle schon angemeldet. Zähler `SC_COUNTER_PENDING`,
  `SC_COUNTER_FROM_HITS` (Messlauf: `fromHits`).
- Nur ein Schritt aus dem Bild: Strahlen von Zellen aus der Liste schauen nur nach. Erster
  Versuch ohne diese Grenze: Ketten solcher Zellen breiteten sich über die Szene aus und
  hielten sich im Inneren geschlossener Meshes selbst am Leben (car: 2 200 Zellen außerhalb,
  Sonnenanteil 0,04 statt 0,55).
- Strahlbudget: zuerst die Zellen im Bild (`maxRaysPerCell`), Zellen aus der Liste ein Viertel
  davon vom Rest. Ohne das stieg der Trace in Room 0 (DX11) auf 1,9 ms.
- `KromCsmVisibilityLoad`: Punkte außerhalb des Kamera-Frustums gelten als „nicht in den
  Kaskaden“ (Verdeckungsstrahl). Die Kaskadenwahl klemmt die Sichttiefe auf `nearPlane`;
  Punkte hinter der Kamera landeten in Kaskade 0, deren Schattenkarte ihre Schattenwerfer nicht
  enthalten muss (Messlauf: 24 % Unterschied Kaskaden/Strahlen, danach 0,4 %).
- Test „Radiance cache knows the wall behind the camera“ (WARP): Kamera fest auf +x, die Wand
  x = −2 ist nie im Bild; 144 eingeschwungene Zellen, E = 6,24 (2π = 6,28). Ohne die Änderung
  hätte sie keine Zelle. Suite „GI“ 20/20.
- Messlauf: Die Prüfung Kaskaden gegen Strahlen hat eine absolute Untergrenze (0,002) für
  dunkle Szenen; `KROM_GI_BENCH_CAMERA="px,py,pz,tx,ty,tz"` und
  `KROM_GI_BENCH_CAPTURE_ONLY=1` (nur Bilder, keine Änderungen, keine Messung).

Ergebnis im Raum des Nutzers (Kopie des Projekts, Kamera neben dem Drachen): „indirekt diffus“
mit GI praktisch schwarz (vorher deutlich Himmelslicht), mittlere Cache-Irradiance 0,0001.
Restliche Helligkeit im Bild: Skybox-Spiegelungen und Auto-Exposure (Paket 5).

Messwerte danach (GTX 1660, x64-Release; Room 0 ist jetzt die Szene des Nutzers mit dem
geschlossenen Raum, Kamera darin):

| Szene, Backend | Cache gesamt | davon Trace | Apply | aktiv / davon aus Treffern | belegt |
|---|---|---|---|---|---|
| car, DX11 | 0,78 ms | 0,43 ms | 0,082 ms | 630 / 88 | 1 069 |
| car, Vulkan | 0,74 ms | 0,28 ms | 0,087 ms | 634 / 92 | 985 |
| Room 0 (Raum), DX11 | 0,53 ms | 0,32 ms | 0,155 ms | 233 / 113 | 625 |
| Room 0 (Raum), Vulkan | 0,50 ms | 0,22 ms | 0,137 ms | 233 / 113 | 368 |

Prüfung danach: `krom_tests` x64-Debug „ALL TESTS PASSED“, Ladetests DX11/Vulkan
(`KROM_VALIDATION=1`), `--gi-bench` unter Vulkan-Validierung ohne Meldung, `--gi-bench`
x64-Release car und Room 0 auf DX11 und Vulkan grün. Messläufe auf einer Kopie des Projekts
(Scratchpad), weil der Nutzer parallel im Editor arbeitete; `projects/` unverändert.

Zweiter Nachtrag (2026-11-26): Spiegelungen mit GI dämpfen

- Der Raum des Nutzers blieb im Bild hell. Ursachen: Skybox-Spiegelungen (Paket 4 ersetzte nur
  den diffusen Anteil) und die Auto-Exposure, die einen dunklen Raum hochregelt.
- `KromGiSpecularScale` (`shaders/pbr_gi.hlsl`): Faktor = Luminanz der GI-Irradiance /
  Luminanz der Probe/IBL-Irradiance (`giBaseIrradiance`, genau die Irradiance, die der alte
  Pfad nahm), höchstens 1, mit `giStrength` überblendet; ohne Umgebungslicht (Luminanz < 1e-5)
  1. Wirkt auf `iblSpecular` (IBL und Probes) und die Clearcoat-Spiegelung; SSR nicht (ersetzt
  die Basisspiegelung, wo es trifft). Im Freien stimmen beide überein (das Fernfeld des Caches
  ist dieselbe Probe/IBL), in geschlossenen Räumen geht die Spiegelung mit dem Cache gegen 0.
- Nachtrag 2026-12-22, nur glatte Flächen (Rauheit bis 0,15, auslaufend bis 0,35): Ab 80 % der Irradiance (`GI_SPECULAR_OPEN`) wird nicht mehr gedämpft, bis 50 %
  (`GI_SPECULAR_OCCLUDED`) gilt das Verhältnis unverändert, dazwischen weicher Übergang. Die Sonden der Radiance
  Cascades weichen auch im Freien um bis zu rund 20 % von der IBL ab. Weil nur dunklere Werte zählten, zeigte die
  glatte Kugel in Level 3 Flecken und eine senkrechte Kante. Auf rauen Wänden bleibt alles wie zuvor; dort
  verstärkte die steilere Kurve das Restflimmern (Room 2, ruhig: 0,44 statt 0,38).
- Debug-Ansicht „Bild: Spiegelungs-Dämpfung“ (`giDebugView` 4). Test „GI dims the environment
  reflection“ (WARP, acht Fälle). Suite „GI“ 21/21.
- Bilder im Raum des Nutzers mit **fester** Belichtung (in der Projektkopie umgestellt): mittlerer
  Pixelwert 0,1/255 mit GI, 0,5/255 ohne. Mit Auto-Exposure (bis +4 EV) erscheint derselbe Raum
  hell; zum Beurteilen dunkler Räume die Belichtung auf „Fest“ stellen.
- Achtung beim Beurteilen der „Bild:“-Ansichten: Sie laufen durch Auto-Exposure und Tonemapping
  (ein Bild aus lauter kleinen Werten wird hochgeregelt).

Dritter Nachtrag (2026-11-26): geschlossener Raum ohne Licht muss schwarz sein

Der Nutzer schloss in car einen Raum ohne Lichtquelle; mit fester Belichtung blieb ein schwacher
Rest. Test „Closed room without light stays black under a bright sky“ (WARP): geschlossene Box,
Emission 0, Fernfeld 0,2·π, feste Kamera. Vorher E ≈ 0,004–0,006 in allen Zellen. Vier Ursachen,
alle behoben:

1. **Festkomma-Rundung**: Summen mit Faktor 1024 und +0,5 gerundet; eine Zelle mit
   E = π/1024 ≈ 0,003 erhielt sich bei Albedo 0,5 selbst (Strahldichte 0,5/1024 → aufgerundet
   1/1024). Jetzt `SC_ACCUM_SCALE` = 2^16 mit zufälliger Rundung (unverzerrt); Strahlen pro Zelle
   und Frame auf 255 begrenzt (Überlaufreserve). Nebenbei trifft der Furnace-Test 2π jetzt auf
   0,005 % (6,2830 statt 6,2798).
2. **Startwert mit Gewicht**: neue Zellen starteten mit dem Fernfeld und Gewicht 4, das im
   gleitenden Mittel lange blieb (nach 100 Strahlen noch 4 % Himmel). Jetzt `SC_START_WEIGHT` 0:
   die ersten eigenen Strahlen ersetzen den Startwert ganz.
3. **Startwert gelesen**: Strahlen anderer Zellen lasen den Startwert (Himmel) einer neu
   angemeldeten Zelle noch im selben Frame. Jetzt liefert eine Zelle ohne eigene Strahlen
   (Gewicht 0) keine weitere Reflexion.
4. **Treffer ohne Zelle**: nahm das Fernfeld. Jetzt nur Emission und Direktlicht der Fläche
   (keine weitere Reflexion); das Fernfeld bleibt Strahlen vorbehalten, die nichts treffen
   (oder einer vollen Sondierkette).

Danach: E = 0,0000 in allen 768 Zellen, auch hinter der Kamera. Suite „GI“ 22/22. Die
Startwerte bleiben für die Anzeige, bis eine Zelle eigene Strahlen hatte (keine Lücken beim
Kameraschwenk). Abweichung: Flächen, die der Cache (noch) nicht kennt, werden eher zu dunkel
als zu hell geschätzt.

Ebenso in der Anzeige (danach noch ein Rest im Raum des Nutzers):

- Resolve (`surface_cache_apply.hlsl`): fehlende Nachbarzellen werden nur noch herausgerechnet
  (normiert), nicht mehr mit dem Fernfeld aufgefüllt; das Fernfeld nur, wenn gar keine Zelle
  gefunden wird. Zellen ohne eigene Strahlen (Gewicht 0) zählen nicht. Vorher kam an Kanten und
  Ecken (Teilabdeckung) Himmelslicht in die Anzeige.
- Hochrechnen (`pbr_gi.hlsl`): ohne Tap in passender Tiefe der nächstgelegene Tap statt des
  Probe/IBL-Pfads (sonst hellte der Himmel jede Silhouette auf); nur reine Himmels-Taps fallen
  zurück. WARP-Test: alle 12 710 Bodenpixel nehmen GI (vorher 98 %).
- Das Sonnenlicht, das durch die Raumkanten dringt (Schattensystem), untersucht eine eigene
  Sitzung.

Vierter Nachtrag (2026-11-26): Schimmern bei ruhender Kamera, Einstellungen speichern

- Das Sonnenleck an den Raumkanten hat eine eigene Sitzung behoben (6da0da9, „Shadows: limit the
  receiver-plane depth term of the filter taps“, wegen des geteilten Ordners auf diesem Branch).
- Schimmern der weißen Wände bei ruhender Kamera = Restrauschen des Caches. Messung (Release,
  car und Room 0, DX11/Vulkan): 32, 64 und 128 Strahlen pro Zelle ergeben dasselbe Rauschen; es
  hängt an der Verlaufslänge in Frames, weil der Startpunkt der Strahlen einer Zelle jedes Frame
  innerhalb der Zelle springt (Anmelde-Jitter). Jetzt: Verlauf mindestens
  `SC_MIN_HISTORY_FRAMES` = 16 Frames der Strahlen der Zelle (`scMaxSamples` bleibt Untergrenze),
  `maxRaysPerCell` bleibt 32.

| Szene, Backend | Rauschen vorher | 128 Strahlen, 12 Frames | 32 Strahlen, 16 Frames | Cache gesamt (32/16) | eingeschwungen |
|---|---|---|---|---|---|
| car, DX11 | 1,2 % | 0,82 % (Trace 1,8 ms) | 0,72 % | 0,87 ms | Frame 36 |
| car, Vulkan | 1,2 % | 0,81 % | 0,71 % | 0,60 ms | Frame 40 |
| Room 0, DX11 | 2,9 % | 1,94 % (Trace 2,5 ms) | 1,38 % | 1,03 ms | Frame 60 |
| Room 0, Vulkan | 2,9 % | 1,91 % | 1,38 % | 0,66 ms | Frame 48 |

  Preis: neue Zellen und Änderungen brauchen etwa 0,5–1 s statt 8 Frames. Ruhiger geht es mit dem
  Regler „GI: Verlauf“.
- Die GI-Einstellungen des Viewports (an/aus, auf Szene anwenden, Stärke, Strahlen, Strahllänge,
  Zellgröße, Verlauf) werden jetzt in `editor/editor.settings` gespeichert (Block
  `surfaceCacheGI`); die Debug-Ansicht startet weiter auf „Aus“.

Offen / für Paket 5:

- Abstimmung GTAO gegen die Verdeckung im Cache (doppelte Abdunklung).
- Schnelleres Einschwingen bei langem Verlauf (z. B. kürzerer Verlauf für frische Zellen,
  zeitliche Glättung im Bildraum mit Reprojektion).
- Zellen aus der Pending-Liste schwingen mit einem Viertel der Strahlen langsamer ein
  (feste Kamera im Furnace: 6,26 statt 6,28 nach 480 Frames).
- Debug-Ansichten ohne Belichtung ausgeben.
- Auto-Exposure hellt dunkle Innenräume auf (gewollt, aber beim Beurteilen beachten).
- Graph-Materialien: der Cache sieht nur `baseColorFactor` (Block.mat = weiß, Albedo 1);
  Graph-Farbknoten und Texturen auswerten.
- Zweiter Schritt aus dem Bild (Ecken, die nur über zwei Reflexionen erreichbar sind) nimmt
  weiter das Fernfeld.
- Zeitliche Glättung mit Reprojektion (braucht View-Projection des Vorframes), weiches
  Überblenden an den Grenzen der Zellstufen (heute harte Kante bei 8, 16, 32 m möglich).
- Transparente Flächen bekommen kein GI (alter Pfad).
- Normal-Maps wirken nicht auf das GI (Normale aus der Tiefe).
- Unterabtastung bei flachem Blickwinkel in der Ferne (siehe Test); Abhilfe wäre ein
  Tiefen-Ebenen-Test statt reiner Tiefendifferenz.
- Lichtlecks der Sonne an dünnen Wandecken (Normal-Bias der Schattenkarte) – kein GI-Thema,
  aber im Raum des Nutzers sichtbar; Kontaktschatten oder überlappende Wände helfen.
- Projekteinstellung, Runtime (`KromWrapper`) und `krom.h`: noch nicht, GI bleibt
  Editor-Testschalter. (Erledigt 2026-12-09, siehe „GI im exportierten Spiel“.)
- Messlauf neu ausführen wie Paket 3; der Lauf misst jetzt zweimal (mit und ohne GI).

Fünfter Nachtrag (2026-11-26): Raum größer als die Strahllänge

Befund des Nutzers: Der geschlossene, unbeleuchtete Raum „Garage“ in car wurde mit der
IBL-Intensität heller (0,01 dunkel, 0,5 deutlich heller). Ursache: Der Raum ist innen
25,4 × 19,9 × 18 m groß (Diagonale 37 m), die Cache-Strahlen endeten nach 15 m und nahmen dann
das Fernfeld (IBL), als hätten sie die Szene verlassen. Der Test „Closed room without light
stays black“ deckte das nicht ab (Box 4 m, Strahlen unbegrenzt).

Messung (Kopie des Projekts, DX11, x64-Release, feste Belichtung, Kamera im Raum; mittlerer
Pixelwert von 255):

| IBL-Intensität | 15 m, vorher | unbegrenzt | 15 m, nachher | ohne GI |
|---|---|---|---|---|
| 0,01 | 0,03 | 0,00 | – | 0,18 |
| 0,5 | 35,9 | 0,41 | 0,42 | 59,3 |
| 2 | 87,5 | 1,72 | 1,71 (Vulkan 1,72) | 118,4 |

- Abdeckung überall grün (Cache), das Licht steckte im Cache selbst. Resolve, Hochrechnen,
  Spiegelungs-Dämpfung und andere Umgebungsterme tragen in diesem Raum nichts bei (mit
  unbegrenzten Strahlen bei Blick auf eine Wand exakt 0, Maximum 0).
- Der Rest (0–1,7, je nach Kamera) ist echtes Licht: „Wand Hinten Kopie“ steht 13 cm über dem
  Boden (Unterkante −1,485, Bodenoberkante −1,615). Sichtbar als dünne Linie an der
  Wandunterkante oder als flackernder Fleck (wenige Strahlen treffen den Spalt).

Änderung:

- Trace-Kernel: Ein Strahl ohne Treffer bis `scRayLength` fragt einen Verdeckungsstrahl
  (`TraceAny` ab der Grenze bis unendlich). Frei: Fernfeld wie bisher. Verdeckt: nur die lokalen
  Probes, nie die globale IBL/Ambient-Farbe (`ScFarFieldIrradiance(p, n, withGlobal)`).
- Standard-Strahllänge 15 m → 0 (unbegrenzt), in `SurfaceCacheSettings` und im Editor. Ein
  gespeicherter Wert in `editor.settings` (z. B. 15) bleibt erhalten und ist jetzt sicher.
- Abweichung mit gesetzter Grenze: Flächen hinter der Grenze tragen kein Licht bei (große
  beleuchtete Hallen werden zu dunkel geschätzt). Deshalb unbegrenzt als Standard.
- Tests (WARP): „Closed room larger than the ray length stays black“ (Box 4 m, Strahlen 3 m,
  Fernfeld 0,2·π: E = 0,0000 in 768 Zellen; ohne den Verdeckungsstrahl E = 0,39) und „Short
  rays with nothing ahead still take the sky“ (Box von außen, Strahlen 3 m: E = 0,6283 = 0,2·π).
  Suite „GI“ 24/24.

Kosten des Trace-Passes (DX11, GTX 1660, x64-Release):

| Szene | 15 m, vorher | 15 m mit Verdeckungsstrahl | unbegrenzt (neuer Standard) |
|---|---|---|---|
| car, außen | 0,43 ms | 0,37 ms | 0,41 ms |
| car, im Raum | 0,15 ms | 0,16 ms | 0,19 ms |
| car + 64 Drachen | 0,63 ms | 0,75 ms | 0,84 ms |

Schwankung zwischen zwei Läufen einige Hundertstel. Im Raum gibt es mit unbegrenzten Strahlen
mehr Zellen aus Treffern (252 → 795 aktive). Vulkan: Bilder im Raum geprüft
(`KROM_VALIDATION=1` ohne Meldung), Zeiten nicht gemessen.

Sechster Nachtrag (2026-11-27/28, uncommittet): Stufen-Überblendung, Wände, bewegte Objekte

Nach der Abnahme im Editor blieben Bildfehler des direkten Auslesens. Gebaut (alles im alten
Auslese-Weg `surface_cache_apply.hlsl` und im Resolve-Kernel; mit Paket 5 nur noch der
Vergleichsweg):

- Stufen-Überblendung `SC_LEVEL_BLEND`: Im äußeren Viertel einer Zellstufe existiert auch die
  nächste Stufe (der Register-Kernel hält beide am Leben), das Auslesen blendet über. Vorher lag
  an den Stufengrenzen (8, 16, 32 m) ein Bogen auf jeder Wand, der mit der Kamera wanderte.
- Wände pro Zelle in `gCellB.w` (`SC_WALL_*`, 4 Bit pro Nachbar in der Flächenebene): Der
  Resolve-Kernel prüft die Linie zwischen den Ankerpunkten zweier Nachbarzellen; steht etwas
  dazwischen, nimmt das Auslesen jenseits davon nichts. Eine Wand zählt nur, wenn sie die Zelle
  über die ganze Breite trennt (zwei weitere Prüfstrahlen entlang der Zellränder) – sonst lagen
  Rechtecke am Fuß von Kisten.
- Anker „im Zweifel“ (`ScAnchorInDoubt`, negativ gespeicherte Ankerdistanz): Zellen in
  geänderten Bereichen liefern keine Wände und keine Nachbar-Mittel, bis ein Kamerastrahl den
  Anker bestätigt oder ersetzt – sonst Blöcke auf dem bewegten Spieler.
- Dirty-Boxen tragen in `w` die Verschiebung des Objekts pro Frame (`CollectDirtyBoxes`); der
  Verlauf dirty gewordener Zellen richtet sich danach (`SC_DIRTY_HISTORY_MIN`/`_MAX`, 4 bis
  48 Frames). Langsam drehende Maske, Anteil Bildpunkte mit Änderung ≥ 6/255 über 90 Frames:
  8,4 % → 4,3 % (2,7 % davon nicht GI).
- Kosten: Die Prüfstrahlen machen den Resolve-Kernel teuer (Room 2: 1,2 ms statt 0,45 ms, car
  0,6–0,7 statt 0,3 ms).

Befund danach (Nutzer, Play-Modus Room 2): Maske flimmert nur noch leicht, dafür flimmert die
Wand am Point Light. Daraus Paket 5.

### Paket 5 (2026-11-28, `feature/gi-resolve`, uncommittet): Final Gather

Auftrag des Nutzers: eine grundsätzliche Lösung für die Bildfehler des direkten Auslesens, kein
weiteres Flickwerk an Zell-Sonderfällen. Plan vorher abgestimmt (zeitliche Glättung im Bildraum,
Final Gather, erst messen).

Messwerkzeug (nur `tests/test_editor_loading_runtime.cpp`):

- `KROM_GI_FLICKER_PLAY=1`: die Flimmer-Fälle laufen im Play-Modus. Der Lauf lädt dafür die
  gebaute Script-DLL (`ReloadProjectScriptModule`; `BeginEditorPlay` allein lädt keine Scripts)
  und greift die Game-Ansicht ab (die Szenenansicht steht im Play-Modus still). Die DLL ist an
  den Projektpfad gebunden: gemessen wird am echten `projects/DemoProject`, nie an einer Kopie.
  Vor dem Lauf `krom_scripts_DemoProject` bauen.
- `KROM_GI_FLICKER_WALK="A:60,W:90"`: hält Tasten in der Game-Ansicht (Spieler läuft). Eine von
  außen gesetzte Position überschreibt der Character-Controller.
- Neues Maß „Jitter“ (`GIJITTER`, `<Fall>_jitter.ppm`, Rohwerte `<Fall>_stats.bin`): Abweichung
  eines Bildpunkts vom Mittel seiner beiden Nachbarframes, gemittelt über das Fenster.
  Gleichmäßige echte Änderung (wanderndes Licht) fällt heraus. Die bisherige Spanne („range“)
  zählt jede Änderung.
- `KROM_GI_FINAL_GATHER=0`: der alte Auslese-Weg (Vergleich im selben Build).
- Achtung: Der erste Fall eines Laufs misst noch während des Einschwingens (Verlauf 256 Frames,
  Vorlauf 180 Frames); langsames Driften im ersten Fall ist das Einschwingen.

Ursachen, gemessen in Room 2 im Play-Modus (Spieler steht am Start, Sammelobjekte hüpfen mit
Point Light):

- Ohne GI-Anwendung sind Wand West, Rampe und Boden ruhig (Spanne 0); mit GI schwankten Wand
  und Rampe um 12–14, die Plattform am Sammelobjekt um 66–77 von 255 (Jitter 1,6).
- Nicht die Ursache: gleichverteilte Lichtauswahl (nach Beitrag gewählt: Jitter 1,56 → 1,59),
  kurzer Verlauf durch Dirty-Boxen (ohne Kürzung 1,16–1,36), Anker im Inneren des Würfels
  (Zellen im Zweifel ohne Strahlen: unverändert).
- Die Ursache war das direkte Auslesen selbst: Mit Final Gather ist dieselbe Fläche ruhig
  (Jitter 0,02–0,05).
- Nebenbefund: Der alte Weg wird im Play-Modus heller (mittlere Bildhelligkeit 29,9 gegen 22
  ruhend); Final Gather bleibt bei der Helligkeit der ruhenden Szene (23–26), und ruhend stimmen
  beide Wege überein (63,9 gegen 64,1; car 24,1 gegen 24,4).

Aufbau:

- **Direktlicht pro Zelle** (`SC_ACCUM_DIRECT`, RGB9E5): Der Resolve-Kernel rechnet es für jede
  aktive Zelle an `SC_DIRECT_POINTS` = 2 gestreuten Punkten um den Anker (nur mit freier Linie
  vom Anker, sonst der Anker selbst), Schattenstrahl zu jedem Licht, gemittelt über
  `SC_DIRECT_FRAMES` = 4 Frames. Strahlen, die die Zelle treffen (Cache und Final Gather), nehmen
  diesen Wert; nur Zellen ohne Wert bekommen einen eigenen Schattenstrahl
  (`ScLocalLightsSampled`: ein lokales Licht nach Beitrag gewählt). Verworfen: Mittel aus den
  Treffern der Cache-Strahlen (eine Bodenzelle unter einer Wand trüge Sonnenlicht in einen
  geschlossenen Raum; der Anker liegt auf der Seite des Betrachters).
- **Fernes und nahes Licht getrennt.** Jede Zelle führt den fernen Anteil ihrer Irradiance
  (`SC_ACCUM_FAR`): Treffer jenseits des Nahradius (`ScNearRadius` = `SC_NEAR_CELLS` × Zellgröße
  der Stufe 0 = 1 m, für alle Stufen; weicher Übergang ab dem halben Radius, `ScFarWeight`),
  Fehlschüsse ganz. Von näheren Treffern gehört der Zelle außerdem, was heller ist als
  `SC_NEAR_CAP` = 4 × die mittlere Strahldichte der Zelle (`ScNearShare`). Der Bildpunkt nimmt
  den fernen Anteil einer Zelle und sammelt den Rest mit einem kurzen Strahl selbst ein. Beide
  Seiten rechnen mit derselben Zelle, es zählt nichts doppelt.
  - Erster Versuch war ein Strahl voller Länge pro Bildpunkt: Plattform ruhig, aber Funken auf
    allen Wänden (Jitter 0,22 → 0,7; ein kleiner heller Fleck wie der Boden unter einem Licht
    wird selten getroffen). Die Zelle kennt solches Licht aus tausenden Strahlen.
  - Nahradius mit der Zellstufe wachsend (2 m ab 8 m Abstand): die kurzen Strahlen einer fernen
    Wand erreichten wieder den hellen Fleck. Deshalb fest 1 m.
- **Zellwahl pro Probe** (`ScGatherCell`): eine Zelle um den Bildpunkt, gewählt mit dem Gewicht
  eines trilinearen Auslesens (Verschiebung um bis zu eine halbe Zelle in der Flächenebene),
  auf einer Normalenachse nach n², im Band vor einer Stufengrenze auf einer der zwei Stufen.
  Bedingungen: die Zelle hat eigene Strahlen, ihr Anker zeigt wie die Fläche, **die Linie vom
  Bildpunkt zum Anker ist frei** (ein Verdeckungsstrahl; ersetzt `SC_WALL_*`). Sonst die eigene
  Zelle, dann zwei Nachbarn in der Flächenebene, zuletzt ein Strahl voller Länge.
  Fehlfarben-Lauf vorher: rund um Kisten lag der Anker auf einer anderen Ebene (Bedingung
  gestrichen: eine Zelle hat einen Anker für alles Gleichgerichtete in ihr), an Kanten fehlte die
  Zelle, neben Bewegtem war die Linie verdeckt.
- **Abfolge statt Zufall:** Strahlrichtung und Zellwahl folgen pro Block einer gleichmäßig
  füllenden Folge (R2/R3 mit eigenem Start pro Block); reiner Zufall ließ das Mittel von 48
  Frames fleckig.
- **Zellrasterung** (`ScCellOf`, betrifft den ganzen Cache): Die Zellkoordinate eines
  Flächenpunkts ist die des Punkts eine Viertelzelle vor der Fläche (entlang der Bucket-Achse).
  Eine Fläche auf einer Zellgrenze (Wand West bei x = −8, Zellen 0,5 m) hatte ihre Zellen sonst
  in zwei Schichten, je nach Rundung des Treffers; die Position aus dem Tiefenpuffer fand
  streifenweise keine oder die schlechtere. Aktive Zellen in Room 2: 1030 → 810–870. Ruhende
  Szene, Bildpunkte mit Spanne ≥ 3: 7,9 % → 1,9 %. Der alte Auslese-Weg ist darauf **nicht**
  angepasst (findet die Zellen, gewichtet entlang der Normalen leicht verschoben).
- **Passes** (`shaders/surface_cache_gather.hlsl`, vier Fullscreen-Pixel-Passes, je eine
  Variante für MSAA-Tiefe):
  1. Trace, 1/4 Auflösung (`SC_GATHER_BLOCK` = 4): pro Block ein Bildpunkt, in einem geordneten
     4 × 4-Muster über 16 Frames jeder einmal. Ziel RGBA16F (Irradiance der Probe, Sichttiefe).
  2. Temporal, volle Auflösung: die Proben des Frames um den Bildpunkt, die auf seiner Fläche
     liegen (Abstand zur Tangentialebene < 1 cm + 1 % der Sichttiefe), eingemischt in den
     Verlauf an der Stelle des Punkts im Vorframe (View-Projection des Vorframes, vier Taps,
     gleiche Ebenenprüfung mit der Vorframe-Kamera). Verlauf bis `gatherMaxHistory` = 48 Frames.
     Alpha: Sichttiefe (16 Bit logarithmisch) und Verlaufslänge (6 Bit) in einer ganzen Zahl.
  3. Filter, volle Auflösung: 3 × 3 mit Schrittweite 2–4 (kurzer Verlauf greift weiter), nur
     Nachbarn auf derselben Ebene, längerer Verlauf zählt mehr. Das Ergebnis ist der Verlauf des
     nächsten Frames.
  4. Ausgabe in `SurfaceCacheGI` (RGBA32F, Format wie bisher, `gi_texel.hlsl`): die PBR-Shader
     und `pbr_gi.hlsl` sind unverändert (Pfad „volle Auflösung“).
- **Kein Umbau an RenderGraph und Frame-Parameterblock.** Die Vorframe-Ansicht steht im eigenen
  Konstantenblock (`SurfaceCacheConstants`, jetzt 288 Byte, Dispatch-Puffer 512 Byte); der
  Frame-Constants-Contributor merkt sich die View-Projection des Frames pro Ansicht
  (`SurfaceCacheViewState`, Schlüssel Welt + Szenenziel). Die Verlaufstexturen gehören dem Addon
  (`CreateRenderTarget`); die Passes 1–3 laufen im `preRenderPassExecutor` des Graph-Passes
  `SurfaceCacheApply` mit eigenem `BeginRenderPass` (Vorbild Outline), Pass 4 ist der Graph-Pass.
  Abweichung vom Vorschlag `ImportHistoryPair`: Der Graph wird nach Struktur zwischengespeichert,
  importierte Handles ließen sich nicht pro Frame tauschen.
  Texturen werden vor dem Öffnen des Passes gebunden (Vulkan bringt sie dort ins Sample-Layout)
  und danach noch einmal (DX11 löst beim Öffnen alle).
- Keine Bewegungsvektoren: Ein Bildpunkt auf etwas Bewegtem findet an seiner alten Stelle eine
  andere Fläche und beginnt seinen Verlauf neu.
- Zelle jetzt `SC_ACCUM_WORDS` = 22 Worte (vorher 12): 12 Direktlicht, 13–15 ferne Summen,
  16–18 ferner Anteil, 19 Gewicht des fernen Anteils, 20–21 offener Anteil (Nachtrag unten).
  Cache pro Welt 25 MB statt 15 MB. Texturen pro Ansicht bei 1080p:
  3 × RGBA32F volle Auflösung (99 MB) + die GI-Textur wie bisher.
- Solange Final Gather an ist (`SC_FLAG_FINAL_GATHER`), rechnet der Resolve-Kernel weder Wände
  noch Nachbar-Mittel.
- Einstellungen: `SurfaceCacheSettings::finalGather` (Standard an), `gatherMaxHistory`;
  Editor: Viewport → „GI: Final Gather“ (gespeichert in `editor.settings`,
  `surfaceCacheGI.finalGather`). Aus: der alte Auslese-Weg.

Messwerte (GTX 1660, Editor-Viewport 1181 × 720, Debug-Build – GPU-Zeiten sind davon
unabhängig; „alt“ = Auslese-Weg mit den Änderungen vom 27./28.11.):

Flimmern Room 2, Play-Modus, Spieler steht, 300 Frames, Endbild (Jitter, ein Bildpunkt je
Fläche):

| Bildpunkt | alt (Vulkan) | Final Gather Vulkan | Final Gather DX11 |
|---|---|---|---|
| Plattform am Sammelobjekt | 1,56 | 0,04 | 0,06 |
| Rampe | 0,10 | 0,00 | 0,02 |
| Wand West (zwei Punkte) | 0,22 / 0,22 | 0,11 / 0,11 | 0,19 / 0,16 |
| Rückwand | 0,08 | 0,07 | 0,05 |
| Boden vorn | 0,00 | 0,00 | 0,00 |

Spanne über die Fläche (Mittel, Stufen von 255), Endbild / nur GI: Wand West 12,3 / 17,2 →
2,7 / 7,7; Rampe 10,6 / 11,8 → 1,4 / 2,9; Plattform West 76,7 / 71,5 → 5,7 / 9,5 (der Rest auf
der Plattform ist das wandernde Direktlicht: ohne GI-Anwendung 3,4).

Ruhende Szene (Editor, 300 Frames, Vulkan):

| | Room 2 alt | Room 2 Final Gather | car alt | car Final Gather |
|---|---|---|---|---|
| mittlere Helligkeit | 64,1 | 63,9 | 24,4 | 24,1 |
| Bildpunkte mit Spanne ≥ 3 | 0,3–0,5 % | 1,9 % | 0,05 % | 1,3 % |
| Bildpunkte mit Spanne ≥ 6 | 0,01 % | 0,05 % | 0,00 % | 0,22 % |
| Spanne, 99. Perzentil | 2,9 | 3,7 | 2,0 | 3,0 |

GPU-Zeit pro Frame in ms:

| Szene, Backend | Register | Trace | Resolve | Auslesen / Final Gather | Summe |
|---|---|---|---|---|---|
| Room 2, Vulkan, alt | 0,25 | 0,35 | 1,22 | 0,76 | 2,58 |
| Room 2, Vulkan, Final Gather | 0,27 | 0,34 | 0,46 | 1,42 | 2,48 |
| Room 2, DX11, alt | 0,18 | 0,61 | 1,29 | 0,78 | 2,85 |
| Room 2, DX11, Final Gather | 0,18 | 0,60 | 0,40 | 1,43 | 2,61 |
| car, Vulkan, alt | 0,19 | 0,29 | 0,68 | 0,84 | 2,00 |
| car, Vulkan, Final Gather | 0,20 | 0,30 | 0,32 | 1,22 | 2,03 |
| car, DX11, alt | 0,16 | 0,57 | 0,61 | 0,90 | 2,23 |
| car, DX11, Final Gather | 0,16 | 0,59 | 0,27 | 1,23 | 2,25 |

Einordnung: Final Gather selbst kostet 0,4–0,7 ms mehr als das Auslesen, der Resolve-Kernel
0,3–0,9 ms weniger (keine Wand-Prüfstrahlen); in der Summe gleich. Aufteilung von Final Gather
(Room 2, Vulkan): die drei Passes in voller Auflösung 0,55 ms, der Trace-Pass der Rest. Mit
einer Probe pro 2 × 2 Bildpunkte kostete der Trace-Pass allein 1,5 ms (zusammen 2,08 ms), bei
gleichem Flimmern – deshalb 4 × 4. Die Abschätzung „520 000 Strahlen, 1–3 ms zusätzlich“ aus
dem Auftrag traf für 2 × 2 zu (bei 1080p hochgerechnet etwa 5 ms).

Prüfung:

- `krom_tests --gi` x64-Debug: 24/24 (alle Furnace- und Dunkelraum-Tests mit Direktlicht,
  fernem Anteil und neuer Zellrasterung; Übersetzung der acht Final-Gather-Shader mit FXC und
  DXC).
- Vulkan mit `KROM_VALIDATION=1` (Room 2, Play): keine Meldung (Stand vor Nahdeckel und
  Zellrasterung; danach nur Shader-Logik geändert).
- Messläufe am echten Projekt: Szenen, `editor.settings` und `krom-project.json` danach
  unverändert (Prüfsumme).

Nachtrag nach dem ersten Test im Release-Editor (2026-11-28): laufender Spieler

Befund des Nutzers: Geht der Spieler, ziehen hinter ihm dunkle Flecken am Boden nach, insgesamt
alles unruhig. Die Messung mit stehendem Spieler hatte das nicht gezeigt. Nachgestellt mit
`KROM_GI_FLICKER_WALK` und `KROM_GI_FLICKER_DUMP=<n>` (jedes n-te Bild eines Falls als
`<Fall>_f<Frame>.ppm`): in der GI-Ansicht zellgroße dunkle Flecken neben und hinter dem
Spieler, körniger Boden.

- **Ursache:** Der ferne Anteil einer Zelle enthielt die Verdeckung am Ankerpunkt. Strahlen,
  die im Nahbereich etwas treffen, zählen im fernen Anteil 0; eine Zelle, deren Anker unter oder
  neben dem Spieler lag, war deshalb dunkel, für alle Bildpunkte der Zelle und (langer Verlauf)
  noch lange nach dem Weitergehen.
- **Offener Anteil** (`SC_ACCUM_OPEN`): Die Zelle führt den Anteil ihrer Strahlen, den nichts
  Nahes aufhält (Mittel von `ScFarWeight`, Fehlschuss = 1). Der Bildpunkt nimmt
  ferner Anteil / offener Anteil (Licht aus der Ferne pro freie Richtung) und zählt es so weit,
  wie sein eigener kurzer Strahl frei bleibt (`ScFarWeight` des Treffers, Fehlschuss = 1).
  Zellen mit offenem Anteil unter `SC_GATHER_MIN_OPEN` = 0,25 nimmt er nicht (Nachbarn).
  Näherung dabei: Licht aus der Ferne und Verdeckung in der Nähe gelten als unabhängig (wie bei
  Ambient Occlusion); der zu helle Rest naher Treffer (`SC_NEAR_CAP`) wird mit durch den offenen
  Anteil geteilt.
- **Eigener Verlauf des fernen Anteils** (`SC_ACCUM_FAR_WEIGHT`): wie der der Zelle, vom
  Änderungsdetektor genauso gekürzt, aber nicht von Dirty-Boxen. Was sich neben einer Zelle
  bewegt, liegt im Nahbereich. Allein (ohne den offenen Anteil) hat das die Flecken verlängert.
- **Kurzer Bild-Verlauf neben Bewegtem** (`ScGatherMoverHistory`): Der Temporal-Pass bekommt
  die Dirty-Boxen des Frames (`SurfaceCacheGrid::frameDirtyBoxes`). Bildpunkte im Umkreis des
  Nahradius behalten so viele Frames, wie das Objekt für drei Zehntel des Nahradius braucht,
  mindestens 4 (laufender Spieler etwa 6, langsam hüpfendes Sammelobjekt fast alle). Mit einem
  Zehntel wurde die Plattform am Sammelobjekt wieder unruhig (Jitter über die Fläche 0,14 →
  0,25, nur GI 0,12 → 0,82; mit drei Zehnteln 0,17 bzw. 0,48 – im Debug-Lauf ist die
  Verschiebung pro Frame etwa dreimal so groß wie bei 60 Bildern).
- **Eingeschwungene Zellen zuerst:** Die vier Versuche der Zellwahl nehmen nur Zellen mit
  mindestens `SC_GATHER_SETTLED_FRAMES` = 16 Frames eigener Strahlen im fernen Anteil; erst
  danach die eigene Zelle in jedem Alter.
- Ergebnis in den Einzelbildern (Debug, Vulkan): dunkle Flecken weg, Boden glatt. Es bleiben
  Rauschen direkt am Spieler (kurzer Verlauf) und kurz blockige Stellen auf Flächen, die neu
  ins Bild kommen (Zellen noch nicht eingeschwungen).
- Nachmessung: `krom_tests --gi` 24/24. Room 2 ruhend: Bildpunkte mit Spanne ≥ 3: 2,15 %,
  99. Perzentil 3,9 (wie vorher). Play, Spieler steht (Vulkan / DX11): Wand West 0,13 / 0,12,
  Rampe 0,03 / 0,01, Rückwand 0,09 / 0,13, Plattform-Punkt 0,10 / 0,08.
- Kosten danach (Room 2, während Blender und Chrome liefen; der Opaque-Pass lag in diesen Läufen
  bei 1,8–2,3 statt 1,1 ms, die Werte sind nur untereinander vergleichbar): Vulkan Final Gather
  2,28 ms (Apply 1,43, Resolve 0,35) gegen alt 2,21 ms (Apply 0,82, Resolve 0,89); DX11 2,52 ms
  (1,49 / 0,31) gegen 2,39 ms (0,90 / 0,79). Der alte Resolve ist durch die Zellrasterung
  (weniger doppelte Zellen) billiger als in der Tabelle oben.

Nicht geprüft / offen:

- **Abnahme im Release-Editor durch den Nutzer** (Room 2 im Play-Modus: Spieler läuft,
  Sammelobjekte, Maske) – nach dem Nachtrag oben erneut.
- Bewegte Objekte ohne Bewegungsvektoren: nur an Einzelbildern im Debug-Lauf beurteilt, nicht
  in Bewegung bei 60 Bildern. Danach entscheiden, ob Bewegungsvektoren nötig sind.
- Kosten bei 1920 × 1080 (nur 1181 × 720 gemessen) und x64-Release-Lauf.
- Kein eigener WARP-Test für Final Gather (nur Übersetzung); sinnvoll: Furnace über nah + fern
  (Summe muss 2π ergeben) und „geschlossener Raum bleibt schwarz“ durch die Gather-Passes.
- Geskinnte Meshes haben keine Zellen (nicht in der BVH): dort immer der Strahl voller Länge.
- Der Messlauf-Check „sunlit share agrees“ greift nur noch ab 500 Sonnenstrahlen (Treffer auf
  Zellen mit gespeichertem Direktlicht schießen keine).
- Aufräumen nach der Abnahme: alter Auslese-Weg (`surface_cache_apply.hlsl`), `SC_WALL_*`,
  Nachbar-Mittel (`SC_ACCUM_DISPLAY`), `applyHalfResolution`, Test „GI resolve and upsampling“
  auf den neuen Weg umstellen.
- Weiter offen aus Paket 4: GTAO gegen die Verdeckung im Cache, Graph-Materialien,
  Projekteinstellung/Runtime/`krom.h` (erledigt 2026-12-09), transparente Flächen, Normal-Maps.

Nachtrag nach dem zweiten Test im Release-Editor (2026-11-28): Entscheidung für Screen Probes

Befund des Nutzers (Stand vor dem Patch mit Mover-Schritt und `anyFacing`): „katastrophal“,
die Spielfigur rauscht in Bewegung stark, helle Punkte an der Wand um die Lampen-Würfel.

Bewertung: Der Final Gather schießt pro Frame einen Strahl je 16 Bildpunkte und wird erst durch
bis zu 48 Frames Verlauf ruhig. Alles ohne Verlauf (der bewegte Spieler, frei werdende Flächen
hinter ihm, neu ins Bild kommende Flächen) zeigt das rohe Rauschen von etwa einem Strahl pro
Bildpunkt; das ist die Bauart, kein Einzelfehler. Die hellen Punkte sind seltene Nahstrahl-Treffer
auf sehr hellen Stellen, deren Deckel (`SC_NEAR_CAP`) am Zellmittel hängt, das neben einer Lampe
selbst hoch ist. Die Flimmer-Kennzahlen mit stehendem Spieler haben das zweimal nicht gezeigt.

Entscheidung (mit dem Nutzer, 2026-11-28): **Screen Probes** statt Strahlen pro Bildpunkt, ohne
Bewegungsvektoren. Verworfen: Final Gather mit Bewegungsvektoren (Umbau der ganzen Engine,
frei werdende Flächen rauschen trotzdem) und zurück zum direkten Auslesen (harte
Ja/Nein-Entscheidungen an Wänden, Ankern und Bewegtem, mehrfach abgelehnt).

Umsetzung Screen Probes (2026-11-28, uncommittet, `shaders/surface_cache_gather.hlsl`):

- **Probes:** eine je Kachel von 8 × 8 Bildpunkten (`SC_PROBE_SPACING`), auf einem Bildpunkt der
  Kachel, der jedes Frame wechselt (nach 64 Frames jeder einmal). 16 Strahlen pro Probe und Frame,
  geschichtet über die kosinusgewichtete Halbkugel (4 × 4 Felder, verschoben nach einer gleichmäßig
  füllenden Folge pro Probe). Gleiche Strahlzahl wie ein Strahl je 2 × 2 Bildpunkte.
- **Strahlen voller Länge**, am Treffer das Licht der Zelle (`ScGatherHitRadiance`: Emission +
  Albedo/π · (gespeichertes Direktlicht + Irradiance der Zelle)). Die Zelle wird nur noch am
  Treffer gelesen, nie am Bildpunkt.
  - Verworfen: Aufteilung in fernes Licht aus einer Zelle um die Probe und kurze Nahstrahlen
    (Paket 5). Bei laufendem Spieler lagen zellgroße, scharfkantige Flecken auf den Wänden: Der
    ferne Anteil (`SC_ACCUM_FAR` / `SC_ACCUM_OPEN`) unterscheidet sich von Zelle zu Zelle um bis zu
    Faktor 2, und Zellen, die eine Probe nicht nehmen darf, schneiden das Auslesen ab. Auch
    bilinear über vier Zellen statt zufälliger Zellwahl blieben die Kanten.
- **Ausreißer ohne Lichtverlust:** Pro Probe darf ein Strahl höchstens 4 × das Mittel der anderen
  15 bringen (`SC_PROBE_RAY_CAP`). Was darüber liegt (der Boden direkt unter einem Point Light, ein
  Lampen-Würfel), wird nicht verworfen, sondern über die Probes im Umkreis von 7 × 7 auf derselben
  Fläche gemittelt und wieder addiert (Passes `PROBE_EXCESS`, `PROBE_BLEND`).
  Messung Room 2, Play, Spieler läuft (mittlere Bildhelligkeit, alter Auslese-Weg 27,9):
  Deckel 6 ohne Verteilung 24,2 (ein Achtel Licht fehlt), ohne Deckel 27,5 (überall helle
  Sprenkel in Probe-Größe), Deckel 4 mit Verteilung 28,0 (keine Sprenkel).
  Die Obergrenze `scGatherRadianceCap` (8 × mittlere Strahldichte) gilt für Probe-Strahlen nicht
  mehr; sie allein kostete ein Achtel des Lichts (23,4).
- **Temporal-Pass:** statt der Strahlen des Frames die 3 × 3 Probes um den Bildpunkt, die auf
  seiner Fläche liegen (Ebene und Normale; Probe-Normale oktaedrisch 4 Bit je Achse in Alpha),
  Gewicht nach Bildabstand (σ = eine Kachel). Verlauf, Mover-Behandlung, Filter und Ausgabe wie
  in Paket 5.
- Passes jetzt: Rays (Probes × 16), Probe-Mittel, Überschuss, Verteilung (je Probe-Auflösung),
  Temporal, Filter, Ausgabe (volle Auflösung). Ziele pro Ansicht: Strahlen RGBA16F, drei
  Probe-Texturen RGBA32F, wie bisher Temporal + zwei Verlaufstexturen.

Messwerte (GTX 1660, Viewport 1181 × 720, Debug-Build):

| Vulkan, Room 2 | Final Gather Paket 5 | Screen Probes (mit Zellwahl-Pass) | Screen Probes |
|---|---|---|---|
| Gather | 1,42 ms | 2,72 ms | 1,76 ms |
| Cache + Gather gesamt | 2,48 ms | 3,99 ms | 2,91 ms |

Bei 1920 × 1080 hochgerechnet etwa 4 ms für den Gather (nicht gemessen); bei Bedarf Probes je
16 × 16 Bildpunkte mit 64 Strahlen (gleiche Strahlzahl je Fläche, weniger Probe-Passes) oder
weniger Strahlen pro Probe.

Bild in Bewegung (Einzelbilder, Debug, Room 2 Play, A:60 D:60 W:60, DX11 und Vulkan gleich):
Spielfigur ohne Rauschen, keine Zellblöcke, keine Sprenkel. Es bleibt: eine Fläche, die frisch
ins Bild kommt, ist einige Frames leicht wolkig; vereinzelt sehr schwache Pünktchen an der
Rückwand.

Prüfung: `krom_tests --gi` x64-Debug 24/24 (alle Gather-Shader mit FXC und DXC). Messläufe am
echten Projekt: Szenen, `editor.settings`, `krom-project.json` unverändert (Prüfsumme).

Offen:

- **Abnahme im Release-Editor durch den Nutzer** (Room 2 Play: Spieler läuft, Sammelobjekte,
  Maske; geschlossener Raum bleibt schwarz).
- Aufräumen nach der Abnahme: im Cache nicht mehr gelesen werden ferner Anteil, offener Anteil und
  ihr Verlauf (`SC_ACCUM_FAR*`, `SC_ACCUM_OPEN*`, `ScNearShare`, `SC_NEAR_CAP`), Mover-Schritt der
  Dirty-Boxen im Temporal-Pass prüfen, `gatherRadianceCap`, dazu die Punkte aus Paket 5 (alter
  Auslese-Weg, `SC_WALL_*`, `SC_ACCUM_DISPLAY`, `applyHalfResolution`).
- WARP-Test für die Gather-Passes (Furnace 2π, geschlossener Raum schwarz).
- Kosten bei 1080p und im Release-Lauf.

### Nachtrag: erster Release-Test der Screen Probes (2026-11-28)

Befund des Nutzers: „viel besser, aber nicht perfekt“. Kommt der Spieler an eine Wand, reagiert
das Licht nicht sofort (Video 16-59-26: die nahe Wand bleibt einige Zehntelsekunden wolkig, am
Rand der Spielfigur zieht ein weicher Saum); in `car` verdunkelt der dunkle Raum richtig, aber
langsam.

Ursache: Der Temporal-Pass mischte den Verlauf (bis 48 Frames) ohne Begrenzung ein; Licht, das es
nicht mehr gab, hielt sich für die ganze Verlaufslänge.

Änderungen:

- **Verlauf geklemmt** wie bei TAA: auf Mittel ± 2 Standardabweichungen der Probes um das Pixel
  in diesem Frame (gleiche Gewichte wie die Interpolation), mindestens ± 10 % des Mittels
  (`SC_GATHER_CLAMP_SIGMA`, `SC_GATHER_CLAMP_MIN`).
- **Überschuss weich verteilt**: Gauss mit σ = 2 Probes über ± 4 Probes statt σ = 3 über ± 3.
  Der alte Kern (Gewicht am Rand 0,6) zeigte den Überschuss eines hellen Strahls als Rechteck von
  7 × 7 Probes, an der Rückwand in Room 2 deutlich als flackernde Rechtecke in Zellgröße.

Messung (Debug, Vulkan, Room 2 Play, A:60 D:60 W:60, Szene im Stand des Nutzers nach seinem
Test; die alten Werte oben stammen von einem älteren Szenenstand):

| | Bild-Flimmern mean / p90 | GI-Flimmern mean / p90 | Bild-Helligkeit | GI-Helligkeit |
|---|---|---|---|---|
| ohne Klemmung | 3,99 / 6,61 | 7,45 / 10,52 | 25,6 | 72,5 |
| Klemmung | 3,98 / 6,74 | 5,86 / 7,93 | 25,3 | 66,1 |
| Klemmung + weicher Kern | 4,16 / 7,91 | 6,94 / 9,68 | 26,0 | 72,4 |

Im Bild: mit Klemmung im GI-Bild keine nachhängenden Blöcke mehr; mit dem weichen Kern werden aus
den Rechtecken an der Rückwand runde, weiche Flecken. Die Flecken selbst bleiben im dunklen, nur
indirekt beleuchteten Teil (einzelne helle Strahlen pro Frame). Versuch ohne die Verlaufskürzung
neben Movern: praktisch gleich (4,19 / 6,96), daher beibehalten.

Offen: das Fleckenrauschen in nur indirekt beleuchteten Bereichen (Überschuss über die Zeit
statt nur über den Raum verteilen oder mehr Strahlen je Probe); das langsame Dunkelwerden im
Cache selbst (Weltraum-Zellen), falls die Klemmung es in `car` nicht genug beschleunigt.

**Zurückgenommen (2026-11-28, Release-Test des Nutzers):** Klemmung und weicher Kern zusammen
waren „viel schlechter“: der Raum in `car` flimmert am Eingang extrem, die Reaktion war nicht
schneller. Vermutete Ursache: am Eingang liegen nur ein bis zwei Probes auf der Fläche des Pixels;
ihre Streuung ist dann nahe null und die Klemmung zwingt den Verlauf auf den verrauschten Wert
dieses Frames. Der Shader steht wieder auf dem Stand des ersten Release-Tests (ohne Klemmung,
Kern σ = 3 über ± 3). Lehre: jede Änderung am Temporal-Pass auch in `car` (Eingang des dunklen
Raums) messen, nicht nur in Room 2. Die Messwerte oben gelten nur für Room 2.

## Plan: Flimmern entfernen – Vergleich mit Lumen (UE 5.3), 2026-11-28

Befund (Video `KROM Editor (Vulkan) 2026-11-28 17-44-24.mp4`, Release, zurückgesetzter Stand):
auf Wänden, die nur indirekt beleuchtet sind (Room 2, „Wand Ost“), kochen weiche helle Flecken
von etwa 5–7 Probes Größe, jedes Bild an anderer Stelle. In `car` am Eingang des dunklen Raums
dasselbe, dazu reagiert das Licht langsam.

### Wie Lumen es macht (gelesen in `E:\Program Files\Epic Games\UE_5.3`)

Quellen: `Engine/Shaders/Private/Lumen/LumenScreenProbe{Tracing,Filtering,Gather,ImportanceSampling}.usf`,
Standardwerte aus `Engine/Source/Runtime/Renderer/Private/Lumen/LumenScreenProbe*.cpp`,
`LumenRadiosity.cpp`.

| | Lumen | wir (Stand jetzt) |
|---|---|---|
| Probe-Abstand | 16 × 16 px (`DownsampleFactor` 16) + adaptive Probes bis 4 px, wo die gleichmäßigen nicht passen (Kanten, Eingänge) | 8 × 8 px, nur gleichmäßig |
| Strahlen | 8 × 8 = 64 je Probe, **Importance Sampling** nach BRDF × Probe-Radiance des letzten Frames (`ImportanceSampleProbeRadianceHistory` 1) | 16 je Probe, Kosinus-geschichtet, ohne Wissen, wo es hell ist |
| Strahlen je Pixel | 64 / 256 = 0,25 | 16 / 64 = 0,25 (gleiches Budget) |
| Gespeichert je Probe | **Radiance je Richtung** (Oktaeder 8 × 8) | nur Irradiance (ein Wert) |
| Räumlicher Filter | **je Richtung** über die Nachbar-Probes, 3 Durchgänge × 3 × 3 (`SpatialFilterNumPasses` 3, `HalfKernelSize` 1), Gewicht Tiefe + Winkel zum Treffer des Nachbarn (Kontaktschatten bleiben) | Irradiance über 3 × 3 Probes mit Ebenen-/Normalentest; Überschuss heller Strahlen als Kasten über 7 × 7 |
| Helle Einzelstrahlen | harte Kappung je Strahl (`MaxRayIntensity` 40, auf Belichtung bezogen), Energie geht verloren | Kappung auf 4 × Mittel der anderen, Überschuss räumlich verteilt (→ die Flecken) |
| Irradiance | aus der gefilterten Radiance je Probe (SH), Pixel interpolieren 4 Probes mit Ebenengewicht, Probe-Position jittert | 3 × 3 Probes, Gauss + Ebene + Normale |
| Verlauf (Bild) | höchstens **10 Frames** (`MaxFramesAccumulated`), **keine Nachbarschafts-Klemmung** (`FastUpdateModeUseNeighborhoodClamp` 0) | 48 Frames |
| Schnelles Nachführen | nur wo Strahlen auf **Bewegtes** treffen („traces moving“: Anteil der Strahlen einer Probe, deren Treffer sich bewegt) → Verlauf wird dort gekürzt | Kürzung um Dirty-Boxen herum |
| Licht am Treffer | Surface Cache, selbst gefiltert: Radiosity-Probes alle 4 Texel, räumlicher Filter, 4 Frames Verlauf, Kappung 40 | Zellen; für Bounces seit fb9041b ein Kurzzeitwert |

Kern des Unterschieds: Lumen mittelt **gleiche Richtungen** benachbarter Probes, bevor integriert
wird. Ein heller Fleck, den nur einer von 16 Strahlen einer Probe trifft, trifft im Nachbarn
dieselbe Richtung ebenfalls oder nicht – über 3 × 3 × 3 Durchgänge wird daraus ein glatter Wert
statt eines Flecks. Dazu schickt Importance Sampling die Strahlen dorthin, wo es hell ist. Damit
ist das Einzelbild ruhig genug für 10 Frames Verlauf, und kurzer Verlauf heißt schnelle Reaktion.
Wir dagegen glätten erst nach der Integration (Irradiance) und brauchen deshalb 48 Frames – und
die Klemmung, die das abkürzen sollte, hat das Rauschen durchgelassen (zurückgenommen).

### Schritte (jeder einzeln gemessen: Room 2 Play **und** `car` am Eingang, Einzelbilder + Kennzahlen, DX11 + Vulkan)

0. **Mess-Szenario `car`**: Bench-Fall mit fester Kamera am Eingang des dunklen Raums (aus der
   Editor-Kamera der Szene) und einem „Licht aus“-Ereignis, um die Reaktionszeit in Frames zu
   messen. Außerdem eine Diagnose: Zell-Radiance am Treffer einfrieren (Langzeitwert) – zeigt, ob
   ein Teil des Kochens aus den Zellen selbst kommt.
1. **Radiance je Richtung behalten**: `probeRays` (je Probe 4 × 4 Texel = 16 Richtungen) bleibt
   die Ablage; die Richtung je Texel ist schon geschichtet. Statt RESOLVE/EXCESS/BLEND ein
   räumlicher Filter **je Richtungstexel** über 3 × 3 Probes, 2–3 Durchgänge, Gewichte wie Lumen
   (Ebene/Tiefe; Winkel zum Treffer des Nachbarn, dafür die Trefferdistanz im Alpha). Danach
   Integration zur Irradiance je Probe. Die Richtungen müssen dafür in **Weltraum-Halbkugel um
   die Probe-Normale** gleich gemeint sein (gleiche Schichtung für alle Probes, nur der
   Zufallsversatz innerhalb der Zelle variiert).
2. **Kappung wie Lumen**: harte Kappung je Strahl, bezogen auf die Belichtung (Auto-Exposure
   liefert sie) statt Überschuss-Verteilung. Helligkeitsverlust gegen die Furnace-Probe und den
   alten Mittelwert messen.
3. **Verlauf kürzen**: `gatherMaxHistory` 48 → 10–16, sobald Schritt 1 das Einzelbild beruhigt
   hat. Schnelles Nachführen über „Strahlen treffen Bewegtes“ (Treffer in einer Dirty-Box) statt
   der Kürzung um Dirty-Boxen; keine Nachbarschafts-Klemmung.
4. **Importance Sampling** (größerer Schritt, nur wenn 1–3 nicht reichen): Strahlrichtungen nach
   der reprojizierten Probe-Radiance des letzten Frames verteilen, Gewicht 1/pdf.
5. **Adaptive Probes** an Kanten/Eingängen (wo ein Pixel keine passende Probe findet), falls
   der Eingang in `car` nach 1–3 noch auffällt.

Kosten: Schritt 1 ersetzt drei Passes durch 2–3 Filterpässe in Probe-Auflösung × 16 Texel;
erwartet in der Größenordnung des heutigen EXCESS/BLEND. Wird gemessen.

### Umsetzung Schritt 0 und 1 (2026-11-28)

**Schritt 0 – Messfälle.**
- Neu im Bench: `KROM_GI_FLICKER_STRAFE="dx,dy,dz"` bewegt die Editor-Kamera (nicht in Play)
  in jedem aufgenommenen Frame um diesen Versatz; mit `KROM_GI_BENCH_CAMERA` nah an eine Wand
  gesetzt, ist das der Fall „Kamera fährt durch den Raum“ aus dem Video. Mit fester Kamera
  flimmert Room 2 kaum (Bereich p90 0,9) – das Kochen entsteht erst in Bewegung.
- `car`: die gespeicherte Editor-Kamera steht im geschlossenen Raum, das Bild ist dort
  vollständig schwarz (richtig). Die Garage ist von außen rundum geschlossen; was „Eingang“
  meint (vermutlich das Hineinfahren der Kamera), ist noch mit dem Nutzer zu klären, danach
  ein Strafe-Lauf durch die Wand.
- Achtung: der Bench speichert beim Szenenwechsel die Szenen (`editor scene saved`); bei `car`
  änderte sich dabei der Inhalt. Projektdateien vor jedem Lauf sichern und danach zurückspielen.

**Schritt 1 – Filter je Richtung (wie Lumen).**
- `SC_GATHER_RAYS` schreibt in Alpha die Trefferdistanz (`SC_PROBE_NO_HIT` = 30000 ohne
  Treffer, −1 für eine Probe auf dem Himmel).
- Neu `SC_GATHER_RAY_FILTER`, 3 Durchgänge (Ping-Pong `probeRays`/`probeRaysB`, RGBA16F): je
  Richtungstexel das Mittel mit demselben Texel der 3 × 3 Nachbar-Probes auf derselben Fläche
  (Ebene, Normale ≥ 0,8) und mit Winkelgewicht wie Lumen (Treffer des Nachbarn, Distanz auf die
  eigene begrenzt, aus Sicht dieser Probe höchstens 10° neben der Richtung).
- Neu `SC_GATHER_PROBE_INTEGRATE`: Mittel der 16 gefilterten Texel = Irradiance der Probe.
- Entfallen: `SC_GATHER_PROBE_RESOLVE/EXCESS/BLEND`, `SC_PROBE_RAY_CAP`, Ziele
  `probeCalm`/`probeExcess`. Temporal, Filter, Ausgabe unverändert (Verlauf weiter 48).

Messung (Debug, Room 2 Play, A:60 D:60 W:60, gleicher Szenenstand):

| | Bild-Flimmern mean / p90 | GI-Flimmern mean / p90 | Bild-Helligkeit |
|---|---|---|---|
| vorher (Vulkan) | 3,99 / 6,61 | 7,45 / 10,52 | 25,6 |
| Schritt 1 (Vulkan) | 3,69 / 5,96 | 4,47 / 6,23 | 25,5 |
| vorher (DX11, älterer Szenenstand) | 3,84 / 6,14 | – | 27,4 |
| Schritt 1 (DX11) | 3,68 / 6,14 | 5,32 / 7,08 | 26,2 |

Im Bild (Vulkan): die Rückwand, auf der vorher Rechtecke in 7 × 7-Probe-Größe kochten, ist
glatt; Kontaktschatten an Kisten/Treppe bleiben, kein Licht durch Wände. DX11: deutlich ruhiger
als vorher, an der rechten Wand in einzelnen Frames noch weiche Flecken. Restflecken = einzelne
sehr helle Strahlen ohne Kappung → Schritt 2 (harte Kappung je Strahl).

Kosten (Vulkan, Debug-Build, Room 2): Gather 2,22 ms statt 1,76 ms (+0,46 ms). Der Filter
rechnet für jede Nachbar-Probe Position und Normale aus der Tiefe neu (je 5 Tiefenwerte);
eine Probe-Info-Textur (Position/Normale einmal je Probe) würde das sparen.

Prüfung: `krom_tests --gi` x64-Debug 24/24 (alle Gather-Shader mit FXC und DXC).

### Flecken durch bewegtes Licht (Room 2 Play), nach Lumen behoben (2026-11-28)

Befund (Video `KROM Editor (Vulkan) 2026-11-28 19-30-25.mp4`): runde helle Flecken auf der Wand,
sobald ein hüpfendes Sammelobjekt mit Punktlicht in der Nähe ist. Zwei Abweichungen von Lumen:

1. **Licht am Treffer.** Ein Gather-Strahl, dessen Zelle noch kein gespeichertes Direktlicht hat,
   würfelte selbst ein Licht aus (`ScLocalLightsSampled`) – an Bewegtem ständig, dicht am
   Punktlicht sehr hell. Lumens Screen Probes lesen nur den Surface Cache (Direktlicht je Card für
   alle Lichter); jetzt nimmt der Strahl nur das gespeicherte Direktlicht der Zelle, ohne eines 0.
2. **Verlauf.** Eigene Kürzung auf ~4 Frames neben Movern entfernt (ließ jeden hellen Strahl an
   den Sammelobjekten ungedämpft durch). `gatherMaxHistory` 48 → 10 wie Lumen
   (`r.Lumen.ScreenProbeGather.Temporal.MaxFramesAccumulated` 10). Lumens „Fast Update“ (Verlauf
   kürzen, wo Strahlen bewegte Geometrie treffen, `IsTraceMoving`) ist noch nicht übernommen.

Nicht umgesetzt: harte Kappung je Strahl (`MaxRayIntensity` 40, auf die Belichtung bezogen) –
die Belichtung liegt nur auf der GPU im Forward-Add-on (`ForwardAutoExposure`), der GI-Teil hat
keinen Zugriff; braucht eine Schnittstelle zwischen den Add-ons.

Prüfung: `krom_tests --gi` x64-Debug 24/24; Debug-Ladetests (Vulkan, DX11) gebaut. Kein
Messlauf (auf Wunsch des Nutzers), Abnahme im Release-Editor offen.

### Room 2: Albedo nach Lumen, Verlauf wieder 48 (2026-11-28)

Befund: Nach „Verlauf 10“ flimmerte Room 2 auch ohne Play stärker. Room 2 ist fast nur indirekt
beleuchtet (Sonne 0,1, IBL 0,05; aktiv ein Punktlicht im Sammelobjekt, Reichweite 3 m, und ein
Spot) – kleine helle Lichtflecken auf weißem Boden (`Wand.mat`: Grundfarbe 1,0). car dagegen:
Sonne 10, IBL 1. Unreal-Doku: es gibt eine Grenze, wie klein und hell Lichtquellen sein können,
bevor Rauschen entsteht (Gegenmittel dort: Final Gather Quality). Nutzer: Metall/Rauheit 0,5 an
der Wand viel besser, aber noch leicht da.

Änderungen:

- **Cache-Albedo wie Lumens Surface Cache**: `Grundfarbe × (1 − Metall) + Glanzfarbe × 0,45`
  (`LumenCardPixelShader.usf`, `EnvBRDFApproxFullyRough` in `BRDF.ush`; Glanzfarbe =
  lerp(0,08 × specularFactor, Grundfarbe, Metall)), höchstens 0,99
  (`DecodeSurfaceCacheAlbedo` in `LumenSurfaceCache.ush`: sonst explodiert Mehrfach-Bounce).
  Vorher nahm der Cache nur die Grundfarbe; eine weiße Wand gab bei jedem Bounce alles zurück.
  `metallicFactor`/`specularFactor` gehen über die frei gewordenen Konstanten
  (`materialMetallic`/`materialSpecular`, vorher `gatherRadianceCap`/Pad) an den Material-Kernel.
  Metall-Texturen werden (wie Albedo nur als Mittel) noch nicht berücksichtigt.
- **Verlauf wieder 48 Frames.** Lumens 10 Frames setzen TSR danach voraus, das nochmals über
  viele Frames mittelt; die Engine hat kein TAA/TSR (nur FXAA/SMAA/MSAA). Bewusste Abweichung.

Prüfung: `krom_tests --gi` x64-Debug 24/24, Debug-Ladetests (Vulkan, DX11) gebaut. Kein
Messlauf; Abnahme im Release-Editor offen.

Nächster Lumen-Schritt bei Restflimmern: Importance Sampling der Probe-Strahlen nach der
Radiance des letzten Frames (`LumenScreenProbeImportanceSampling.usf`) – unser Gegenstück zur
„Final Gather Quality“.

**Release-Test des Nutzers (2026-11-28):** „viel besser“ – Artefakte nur noch bei sehr schneller
Kamerabewegung (frisch sichtbare Flächen ohne Verlauf). Lumen hat dieselbe Grenze (Doku:
schnelle Kamerabewegung lässt indirektes Licht „einploppen“), dort zusätzlich von TSR gedämpft.

### Kappung je Strahl nach Lumen (2026-11-28)

Wie Lumen (`LumenScreenProbeFiltering.usf`, `r.Lumen.ScreenProbeGather.MaxRayIntensity` = 40 in
vorbelichteten Einheiten): im Strahl-Pass wird die hellste Farbkomponente der Radiance eines
Strahls auf `40 / 2^EV` begrenzt (Farbe bleibt), auch für Strahlen in den Himmel.

Belichtung: die App reicht die angewandte Belichtung jedes Frame in
`SurfaceCacheSettings::exposureEv` (gemessene inkl. Korrektur aus `AutoExposureStatus`, solange die
Automatik einen Wert hat, sonst die feste aus den Tonemap-Einstellungen); über
`SurfaceCacheConstants::gatherMaxRayRadiance` an den Shader (Konstanten 288 → 304 Byte).
Abweichung: der gemessene Wert kommt per Rücklesung 2–3 Frames spät (Lumen: Vorbelichtung des
letzten Frames) – für eine Kappung ohne Bedeutung. Ohne Editor-Kontext (Spiel-Export) bleibt
EV 0, also Kappung 40.

Prüfung: `krom_tests --gi` x64-Debug 24/24; Debug-Ladetests und Editor gebaut. Kein Messlauf.

**Release-Test nach der Kappung (2026-11-28):** „alles sauber, sehr gut“. Beobachtung des Nutzers:
es scheint wieder mehr Licht in den Raum hinein – bleibt vorerst so. Sicherung dieses Stands der
GI-Dateien im Notizordner der Sitzung (`stand-2026-11-28-sauber`).

## Plan: Screen Probes im Aufbau von Lumen (nach 30f966e)

Quellen (UE 5.3): `LumenScreenProbeGather.usf/.cpp`, `LumenScreenProbeTracingCommon.ush`,
`LumenScreenProbeImportanceSampling.usf/.cpp`, `LumenScreenProbeFiltering.usf/.cpp`.

Lumen gegen uns:

| | Lumen | wir (30f966e) |
|---|---|---|
| Probe-Abstand | 16 × 16 px (`DownsampleFactor` 16), Position je Frame in der Kachel gejittert (8 Stellungen) + **adaptive Probes** bis 4 px, wo die Kachel-Probe nicht passt (`AdaptiveProbeMinDownsampleFactor` 4, `AllocationFraction` 0,5) | 8 × 8 px, 64 Stellungen, keine adaptiven |
| Richtungen | 8 × 8 Oktaeder, **ganze Kugel**, flächentreu (`EquiAreaSphericalMapping`), Texelmitte je Kachel und Frame gejittert | 4 × 4 geschichtet, Halbkugel um die Probe-Normale |
| Strahlwahl | **Strukturiertes Importance Sampling**: PDF = BRDF (SH der Kosinuskeulen aller Pixel der Kachel auf der Probe-Ebene) × Licht (Radiance der Probes des letzten Frames, reprojiziert); Texel unter `MinPDFToTrace` 0,1 bekommen keinen Strahl, die frei gewordenen Strahlen teilen die Texel mit der höchsten PDF in 4 feinere | gleichmäßig |
| Ablage | Radiance je Richtungstexel (Gewicht nach Teilungsebene) | Irradiance je Strahl |
| Filter | je Richtung über 3 × 3 Probes, 3 Durchgänge | gleich (seit 30f966e) |
| Integration | SH3 der Radiance je Probe; jeder Pixel interpoliert 4 Probes (Kachelgitter, Ebenengewicht) und wertet die SH mit **seiner** Normale aus | Mittel der Strahlen je Probe (Probe-Normale), Pixel nimmt 3 × 3 Probes mit Normalentest |

### Phasen (jede einzeln baubar, getestet, committet)

**A – Probe-Aufbau wie Lumen (ohne Importance Sampling).** 16 × 16-Kacheln mit Jitter, 8 × 8
Oktaeder-Richtungen über die Kugel, Strahlen unter der Probe-Ebene nicht verfolgen, Filter je
Richtung (bleibt), Integration zu SH3, Pixel-Interpolation über 4 Probes mit SH-Auswertung.
Gleiche Strahlzahl je Pixel wie heute. Allein bringt A wenig gegen das Rauschen; es ist die
Voraussetzung für B. Ohne C sind Kanten/Eingänge mit 16-px-Probes gröber als heute.

**B – Importance Sampling.** BRDF-PDF und Licht-PDF wie Lumen, Strahlerzeugung mit Sortierung
und Teilung (Compute mit groupshared, wie `ScreenProbeGenerateRaysCS`), Zusammenführen mit
Gewicht nach Teilungsebene (`ScreenProbeCompositeTracesWithScatterCS`). Das ist der Schritt, der
in Room 2 die Strahlen auf die hellen Flecken lenkt.

**C – Adaptive Probes** an Kanten und Eingängen, wo die Kachel-Probe nicht auf der Fläche des
Pixels liegt.

Abnahme je Phase: Nutzer im Release-Editor (Room 2 ohne/mit Play, car), Tests DX11/Vulkan grün.

### Phase A umgesetzt (2026-11-28, uncommittet)

- Probes je 16 × 16 px, Position je Frame per Hammersley über 8 Stellungen (Lumen
  `GetScreenTileJitter`).
- 8 × 8 Richtungen über die ganze Kugel (`EquiAreaSphericalMapping` übernommen), Texel-Jitter
  je Probe und Frame (R2 statt Lumens Blue Noise). Richtungen unter der Probe-Ebene: kein Strahl
  (Alpha −2), wie Lumens BRDF-Culling. Ray-Pass schreibt jetzt Radiance, nicht Irradiance.
- Filter je Richtung unverändert; ein Texel ist jetzt für alle Probes dieselbe Weltrichtung.
- `SC_GATHER_PROBE_INTEGRATE`: SH3 der Radiance (3 × 3 Texel je Probe, c = 4π/N · Σ L·Y).
- Temporal: die 4 Probes der Zelle im Kachelgitter (bilinear × Ebenen-/Normalengewicht), SH
  mit der Normale des Pixels ausgewertet (A0 = π, A1 = 2π/3, A2 = π/4); Rückfall: beste der
  3 × 3 Probes.
- Prüfung: `krom_tests --gi` 24/24 (FXC/DXC), ein Kontrolllauf Room 2 Play (Vulkan, Debug):
  Bild plausibel und glatt; Bild-Helligkeit 21,6, Flimmern GI p90 0,34 / p99 11,9.
- Panne beim Lauf: das alte Wiederherstellungsskript spielte eine Sicherung von 18:20 über sechs
  Projektdateien (Editor-Daten des Nutzers überschrieben, Spielinhalte laut .kscene-Export
  unverändert). Ersetzt durch `guard.sh before|after` (Sicherung direkt vor dem Lauf).

**Release-Test Phase A (2026-11-28):** „super“. Offen für später: das Licht reagiert sehr träge
(Verlauf 48 Frames ohne Lumens Fast Update; Lumen: 10 Frames + TSR, Fast Update bei bewegten
Treffern).

### Phase B umgesetzt (2026-11-28, uncommittet)

- `SC_GATHER_GENERATE` (Compute, eine Gruppe à 8 × 8 Threads je Probe) wie Lumens
  `ScreenProbeGenerateRaysCS`: PDF = BRDF (Kosinus zur Probe-Normale; Lumens Variante ohne SH,
  mit der Probe-Normale statt aller Kachel-Normalen) × Licht-PDF (Luminanz der gefilterten
  Radiance der 2 × 2 Probes des letzten Frames an der reprojizierten Stelle, Ebenentest wie Lumen;
  ohne alle 4: gleichmäßig, wie Lumen ohne Radiance Cache), normiert × 64; `MinPDFToTrace` 0,1;
  Sortierung und Teilung je 3 schwacher Strahlen in eine Viertelung des nächststärksten.
  Ausgabe `probeRayInfo` (Texel + Ebene je Strahl).
- `SC_GATHER_RAYS` folgt der Strahlinfo (8 × 8 oder geteilt 16 × 16), Ziel `probeTraces`.
- Neu `SC_GATHER_COMPOSITE` wie `ScreenProbeCompositeTracesWithScatterCS` (ohne das Dithern in
  Nachbar-Texel): geteilte Richtung = Summe ihrer 4 Strahlen × ¼.
- Danach Filter je Richtung, SH3, Temporal unverändert. Der Licht-Verlauf ist das gefilterte
  Ergebnis des letzten Frames (`probeRaysB`) und dessen Probe-Atlas.
- Prüfung: `krom_tests --gi` 24/24 inkl. Generate-Compute (FXC/DXC), ein Kontrolllauf Room 2
  Play (Vulkan, Debug): Bild unverändert plausibel, keine Fehler; Kennzahlen praktisch gleich
  wie Phase A (GI-Flimmern p99 12,2 statt 11,9) – Wirkung auf die hellen Flecken muss der
  Release-Test zeigen.

**Release-Test Phase B (2026-11-28):** „ok, Bild schön und sauber“. Offen für später: der
geschlossene Raum in Room 0 (Raum mit dem Drachen) wird nicht dunkel und wird manchmal von selbst
dunkel, ohne Zutun des Nutzers.

### Phase C umgesetzt (2026-11-28, uncommittet)

- `SC_GATHER_PLACE` (Compute) wie Lumens `ScreenProbeAdaptivePlacementCS`: Durchgang 0 leert die
  Listen, dann auf dem Raster 8 und 4 px (nur Punkte, die nicht auf dem gröberen liegen): bekommt
  der Pixel von den vorhandenen Probes zusammen < 0,01 Gewicht, entsteht dort eine adaptive Probe.
  Höchstens halb so viele wie gleichmäßige (`AdaptiveProbeAllocationFraction` 0,5), bis 16 je
  Kachel. Ablage: Puffer `probeAdaptive` (Anzahl, Pixel) und `probeTileLists` (je Kachel Anzahl +
  Indizes); im Atlas als zusätzliche Zeilen unter den gleichmäßigen Probes.
- Alle Probe-Passes (Generate, Rays, Composite, Filter, Integrate) laufen über den ganzen Atlas;
  `ScProbePixelOf` liefert die Position auch für adaptive Probes (Puffer auf t6/t7).
- Filter: Nachbarn sind die gleichmäßigen Probes der Kacheln um die Kachel der Probe (wie Lumen
  ohne `FILTER_SEARCH_ADAPTIVE_PROBES`).
- Pixel-Interpolation jetzt genau wie `CalculateUpsampleInterpolationWeights`: bilinear (um 1 px
  erweitert) × exp2(−10000·(Ebenenabstand/Tiefe)²); Ecken ≤ 0,01 nehmen die beste adaptive
  Probe ihrer Kachel (Ebenengewicht × (1 − kleinerer Achsabstand/16)). Beibehalten: Normalentest
  (≥ 0,8) und der Rückfall auf die beste der 3 × 3 Probes.
- Prüfung: `krom_tests --gi` 24/24 (inkl. Place- und Generate-Compute, FXC/DXC), Kontrolllauf
  Room 2 Play ohne Fehler, Bild wie Phase B; ob/wie viele adaptive Probes entstehen, ist nicht
  gesondert ausgelesen.

**Release-Test Phase C (2026-11-28):** car mit geöffneter Garage, Sonne fällt durch zwei
Öffnungen: „sieht sehr realistisch aus“.

### Träge Lichtreaktion (2026-11-28, uncommittet)

Messung (car, Kamera vor der Garage, `light_step_gi`: Lichter × 3, Anteil des Sprungs nach n
Frames; Debug, Vulkan):

| | 8 | 16 | 32 | 64 | ≥ 90 % ab Frame |
|---|---|---|---|---|---|
| Verlauf 48, Treffer liest Langzeit-Mittel | 12 % | 28 % | 56 % | 87 % | 69 |
| Verlauf 48, Treffer liest Kurzzeitwert | 12 % | 28 % | 56 % | 87 % | 69 |
| Verlauf 10, Treffer liest Kurzzeitwert | 34 % | 63 % | 86 % | 98 % | 39 |

Die Trägheit lag fast ganz am Verlauf im Bild. Änderungen, alle nach Lumen:

- **Verlauf 10 Frames** (`Temporal.MaxFramesAccumulated` 10). Mit Phase A–C ist das Einzelbild
  ruhig genug: Room 2 Play GI-Flimmern p90 0,36 → 0,70 (p99 unverändert), in den Einzelbildern
  kein sichtbarer Unterschied.
- **Treffer liest den Kurzzeitwert des Caches** (`SC_ACCUM_BOUNCE`, 2 Frames) statt des
  Langzeit-Mittels – wie Lumens Screen Probes die Radiosity des Surface Cache (4 Frames) lesen.
- **Fast Update**: Strahlen, deren Treffer auf einem Mover liegt (Verschiebung je Frame / Tiefe
  > 0,005, `IsTraceMoving`), werden markiert; je Probe der Anteil (Alpha des 2. SH-Texels, wie
  `ScreenProbeCalculateMovingCS`); der Pixel kürzt seinen Verlauf auf (1 − fast) · 10 mit
  fast = sat(min((sat(anteil/0,1) − 0,2)/0,8, 0,9)). Ohne Lumens Fast-Update-Verlauf.
- Der Rest der Verzögerung (90 % erst nach 39 statt ~20 Frames) liegt im Cache selbst
  (Direktlicht 4 Frames, Bounces 2 Frames, Strahlbudget je Zelle).
- Prüfung: `krom_tests --gi` 24/24, Kontrollläufe ohne Fehler.

**Release-Test Verlauf 10:** schneller, aber in Room 2 wieder leichtes Flackern (ohne TSR).
**Entscheidung:** Standard 20 Frames, im Editor einstellbar („GI: Verlauf (Bilder)“, 4–63,
gespeichert in `editor.settings` → `surfaceCacheGI.gatherHistory`). Bewusste Abweichung von
Lumens 10, solange die Engine kein TSR hat. car-Lichtsprung: 90 % nach 51 Frames
(48: 69, 10: 39).

### Rücknahme Kurzzeitwert + Qualitätsstufe (2026-11-29, uncommittet)

- Treffer liest wieder das Langzeit-Mittel: der Kurzzeitwert brachte keine schnellere Reaktion
  (car-Lichtsprung identisch), nur mehr Unruhe.
- Neue Einstellung „GI: Qualität“ (Editor, `editor.settings` → `gatherQuality`): Standard =
  Probe je 16 px, Hoch = je 8 px (4 × Strahlen) – Lumens `DownsampleFactor`, ab Final Gather
  Quality 6 halbiert. Lumens zweite Stufe (16 × 16 Richtungen je Probe ab Quality 4) nicht
  umgesetzt (Strahlerzeugung ist auf 64 Strahlen je Gruppe gebaut). Bench: `KROM_GI_GATHER_QUALITY`.
- Messung Room 2 (Debug, Vulkan, GTX 1660): Gather 3,9 ms (Standard) gegen 10,6 ms (Hoch).
  Play-Flimmern GI p90 0,48 → 0,41, mean 0,88 → 0,86; in den Einzelbildern kein sichtbarer
  Unterschied. Das Restflimmern in Room 2 hängt also kaum an der Strahlzahl; der Unreal-Weg für
  das letzte Stück ist TSR/TAA.

**Release-Test Qualitätsstufe:** „0 Unterschied“ → wieder entfernt (Probe-Abstand fest 16 px).
Bleibt: Verlauf-Regler „GI: Verlauf (Bilder)“, Standard 20; Treffer liest das Langzeit-Mittel;
Fast Update. Das letzte Stück Ruhe in Room 2 braucht TSR/TAA.

### Decke über sonnigem Boden flackert (car, 2026-12-01)

Befund: in `car` flackert die Decke über den Fensteröffnungen (helle und dunkle Flächen von
Probe-Größe, jedes Bild anders). Direktlicht und Schatten sind Bild für Bild exakt gleich; ohne
indirektes Licht steht die Decke still. Gemessen im Debug-Editor (Vulkan) per MCP: 20 Screenshots,
mittlere Streuung je Pixel im Deckenstreifen.

| Versuch | Streuung | |
|---|---|---|
| Ausgangslage (4 Läufe) | 0,51–0,60 | |
| Verlauf 63 statt 20 | deutlich ruhiger | Rauschen im Einzelbild, kein Fehler im Verlauf |
| ohne Importance Sampling / ohne Probe-Jitter | 0,55 / 0,61 | keine Ursache |
| Filterwinkel 40° statt 10° | 0,48 | verworfen (Kontaktschatten) |
| Zell-Direktlicht 2 → 4 Punkte je Bild | **0,365** | 8 Punkte: 0,367 |

Ursache (Teil): die Gather-Strahlen lesen am Treffer das Direktlicht der Zelle
(`SC_ACCUM_DIRECT`). Zellen auf der Kante des Sonnenflecks schätzen es aus zu wenigen Punkten.
Entscheidend sind die Punkte je Bild, nicht die Mittelung (2 Punkte über 16 Bilder: 0,45).
Umgesetzt: `SC_DIRECT_POINTS` 4, Punkte als R2-Folge je Zelle über die Bilder; Resolve
0,17 → 0,31 ms (Debug, Vulkan). Der Rest ist Probe-Rauschen ohne TSR/TAA.
Achtung: der Editor aus dem Quellbaum kompiliert die Shader aus `shaders/` im Repo, nicht aus
`bin/shaders`.

### Restflimmern im car-Raum: Ursache gefunden, kein Gewinn (2026-12-05)

Befund: Blick von außen (rund 50 m) durch die große Öffnung in den dunklen Raum. Lichtfleck an
der Decke und Ecke oben links flackern groß und langsam (Flecken von 2–3 Probes Breite). Gemessen
im Debug-Editor (DX11, 1251×720) per MCP: 16 Screenshots im Abstand von rund 0,7 s, Ausschnitt
x 430–1000, y 60–560;
„Streuung“ = zeitliche Standardabweichung der 16×16-Blockmittel (Mittel über die Blöcke, 0..255).

Eingrenzung (ohne AA, Ausgangslage 0,085–0,09):

| Versuch | Streuung | |
|---|---|---|
| Zell-Direktlicht eingefroren / dazu Zell-Irradiance | 0,081 / 0,081 | die Zellen sind es nicht |
| Strahl-Jitter aus | 0,022 | Hauptquelle |
| Probe-Positions-Jitter aus | 0,050 | zweite Quelle |
| beide aus, Zellen eingefroren | 0,003 | Rest ist nichts |
| Treffer nur Direktlicht / nur indirekt | 0,065 / 0,013 | das Rauschen ist das Direktlicht am Treffer |

Ursache: gewöhnliches Abtastrauschen der 64 Strahlen je Probe. Aus dieser Entfernung liegen die
Probes 1,3 m auseinander; auf den kleinen Flächen neben hell beschienenen Stellen liegen nur
wenige, der Filter je Richtung findet dort kaum Nachbarn, und der Verlauf von 20 Bildern mittelt
eine nie wiederkehrende Jitter-Folge nicht aus – das Mittel wandert.

Nach Lumen geprüft und ohne Gewinn (verworfen, nicht im Code):

| Versuch | Streuung |
|---|---|
| Upsampling-Jitter je Pixel (`FullResolutionJitterWidth`) | 0,0725 gegen 0,072 |
| Lighting-PDF schon aus Teilverlauf | 0,087 |
| Importance Sampling über 3 Stufen (`SubdivideRaysSerialReference`) | 0,086 |
| Filterwinkel 40° / ohne Winkeltest | 0,075 / 0,070, Bild wird heller |
| Lumens Tiefen-Gewicht statt Ebenen- und Normalentest | 0,108, Bild ändert sich um bis zu 11/255 |
| Verlauf 63 / 10 | 0,046 / 0,139 (63 folgt Lichtwechseln zu träge) |

Versucht und zurückgenommen: Strahl-Jitter mit Periode (wie Lumens Blue Noise mit 64
Zeitscheiben oder die Hammersley-Variante mit 8). In der Messung oben sank die Streuung mit
Periode 32 von 0,087 auf 0,05 (TAA: 0,068 → 0,025) – im Editor flimmerte es aber unverändert
stark. Grund ist die Messung: Screenshots im Abstand von 0,7 s sehen nur die langsame Drift, nicht
den Wechsel von Bild zu Bild. Nachgemessen mit 32 aufeinanderfolgenden Bildern (`screenshot` mit
`frames` 32, Vulkan, Blockmittel im selben Ausschnitt):

| | Streuung über 32 Bilder | Schritt von Bild zu Bild |
|---|---|---|
| ohne Periode (Stand im Code) | 0,056–0,061 | 0,032 |
| Periode 32 | 0,049–0,052 | 0,033 |
| Periode 16 | 0,043–0,046 | 0,033 |
| Periode 8 | 0,037–0,039 | 0,033 |
| TAA, Verlauf 20 | 0,028–0,031 | 0,023 |
| Verlauf 40, ohne AA | 0,026–0,027 | 0,017 |
| Verlauf 40, TAA | 0,022–0,023 | 0,022 |

Die Periode ändert den Schritt von Bild zu Bild nicht; sie nimmt nur die langsame Drift weg und
lässt dafür einen stehenden Fehler (Periode 32: bis 4,6/255 in einem Block) und ein regelmäßiges
Pulsieren zurück. Nur der Verlauf wirkt auf den Schritt (40 statt 20 halbiert ihn), folgt
Lichtwechseln aber träger.

Lehre für künftige Messungen: Flimmern immer mit aufeinanderfolgenden Bildern messen
(`screenshot` `frames`), nicht mit einzelnen Screenshots im Sekundenabstand.

Offen: das Rauschen der Probes selbst ist nur mit dem zu holen, was Lumen für fernes Licht hat –
dem Radiance Cache im Weltraum (Probes in Clipmaps, vorgefiltert, füllt auch die Lighting-PDF) –
oder mit TSR. Das ist ein eigenes, großes Vorhaben.
Neu für solche Messungen: MCP-Werkzeug `gi_settings` (GI an/aus, Stärke, Verlauf, GI-Ansicht,
Cache leeren), siehe `doc/MCP.md`.

Vorab-Messung zum Radiance Cache (DX11, 32 aufeinanderfolgende Bilder): Treffer jenseits einer
Entfernung liefern testweise kein Licht – so viel Rauschen könnte ein Cache für fernes Licht
höchstens wegnehmen (das Bild wird dabei dunkler, die Werte sind also eine Obergrenze).

| Treffer zählen bis | Schritt von Bild zu Bild | stärkste 20 Blöcke (Spanne) |
|---|---|---|
| alle (10 m Strahllänge) | 0,032 | 3,8 |
| 6 m | 0,024 | 3,5 |
| 4 m | 0,019 | 3,1 |
| 2 m | 0,017 | 3,0 |
| 0,5 m | 0,007 | 0,6 |

Die stärksten Flecken stammen von Treffern zwischen 0,5 und 2 m, also aus dem Nahbereich, den
auch bei Lumen die Bildschirm-Probes selbst abdecken. Ein Radiance Cache nähme hier höchstens
ein Viertel bis die Hälfte des mittleren Rauschens weg und fast nichts von den Flecken, die man
sieht. Für diese Stelle ist er also nicht die Lösung.

Mehr Strahlen je Probe (Test: je Texel 2×2 bzw. 4×4 geschichtete Strahlen statt einem, DX11,
32 aufeinanderfolgende Bilder, Verlauf 20, ohne AA):

| Strahlen je Probe | Probe-Positions-Jitter | Schritt von Bild zu Bild | stärkste 20 Blöcke | GI-Pass (Debug) |
|---|---|---|---|---|
| 64 (Stand) | an | 0,027 | 2,4–3,2 | 3,1 ms |
| 256 | an | 0,024 | 2,4–3,0 | 4,5 ms |
| 1024 | an | 0,021 | 2,3–2,7 | 10,6 ms |
| 64 | aus | 0,028 | 2,6–3,5 | |
| 1024 | aus | 0,006 | 0,9–1,3 | |

Befund: es sind zwei etwa gleich große, unabhängige Quellen, die sich gegenseitig verdecken – das
Rauschen der Strahlen und der Positions-Jitter der Probes (8 Positionen im 16-Pixel-Feld; aus
50 m sind das 1,3 m im Raum, die Probe sieht an jeder Position wirklich anderes Licht). Jede
allein zu beheben bringt fast nichts (16-fache Strahlen: −22 % bei gut dreifachen Kosten);
erst beide zusammen −78 %. Mehr Strahlen allein sind also kein Hebel. Der Positions-Jitter selbst
muss bleiben (ohne ihn steht das Probe-Raster im Bild); offen ist, warum sein Wechsel bei uns
bis ins Bild durchschlägt – Verdacht: auf kleinen Flächen findet die Interpolation nur eine
passende Probe, deren Wert mit der Position springt.

Dichtere Probes (Test: `SC_PROBE_SPACING` 8 statt 16, also 4-mal so viele Probes und Strahlen):
Schritt von Bild zu Bild 0,027 → 0,020 (−27 %), stärkste 20 Blöcke 2,8 → 2,2, GI-Pass
3,1 → 7,7 ms (Debug, DX11). Lumen staffelt genau diese beiden Größen über die Qualitätsstufe
(`BaseScalability.ini`: Mittel 32 Pixel / 8×8 Strahlen, Hoch und Epic 16 / 8×8, Cinematic
8 / 16×16); unser Stand entspricht Hoch/Epic.

Fazit der Reihe: das Flimmern ist Unterabtastung – zu wenige Probes und Strahlen für kleine
Flächen neben hellem Licht aus großer Entfernung. Es sinkt nur mit der Wurzel der Abtastungen:
4-fache Kosten bringen rund ein Viertel, erst Lumens Cinematic-Stufe (16-fach) käme auf etwa
die Hälfte bis ein Drittel. Einen Fehler in der Kette, dessen Behebung es ohne Mehrkosten
beruhigt, hat keine der Messungen gezeigt. Billige Hebel bleiben nur Verlauf (träger) und TAA
(−30 %).

### GI-Qualitätsstufe „Sehr hoch“ (2026-12-05)

Umgesetzt nach dem Befund oben: das Probe-Raster ist eine Einstellung statt einer festen
Konstante (`SurfaceCacheSettings::probeSpacing`, im Shader `scGatherProbeSpacing`), wie Lumens
`r.Lumen.ScreenProbeGather.DownsampleFactor`. Editor: Settings > Viewport, „GI: Qualität“ –
„Hoch“ (eine Probe je 16 Pixel, Standard, wie bisher) oder „Sehr hoch“ (je 8 Pixel, 4-mal so
viele Probes und Strahlen). Gespeichert in `editor.settings` (`surfaceCacheGI.quality`), per MCP
über `gi_settings` (`quality`). Umschalten wirkt sofort, die Probe-Ziele werden neu angelegt.

Gemessen in car aus 50 m (Debug, 1251×720, 32 aufeinanderfolgende Bilder, Verlauf 20):

| | Schritt von Bild zu Bild | stärkste 20 Blöcke | GI-Pass |
|---|---|---|---|
| Hoch, ohne AA (DX11 / Vulkan) | 0,031 / 0,032 | 3,5 / 4,1 | 3,0 ms |
| Sehr hoch, ohne AA (DX11 / Vulkan) | 0,019 / 0,019 | 2,1 / 2,2 | 7,9 ms |
| Hoch, TAA (Vulkan) | 0,024 | 2,0 | |
| Sehr hoch, TAA (Vulkan) | 0,022 | 1,1 | |

Room 2: 0,008 → 0,006. Kamerasprung: „Sehr hoch“ schwingt gleich schnell ein, kein Nachziehen.
`krom_tests` und `krom_tests --gi` grün. Die Stufe „Hoch“ kostet so viel wie vorher.
Nicht umgesetzt: Lumens Cinematic-Stufe hat zusätzlich 16×16 statt 8×8 Strahlen je Probe; das
wäre ein Umbau der Strahl-Erzeugung (Compute mit 64 Threads je Probe) und nochmals 4-fache
Kosten.

### Raum aus der Ferne hell: Zellgröße ohne Obergrenze (2026-12-05)

Befund (car, vom Nutzer gefunden): ab etwa 200–250 m Abstand wird der dunkle Raum hell, auch in
der Ansicht „nur indirektes Licht“. Bis 150 m bleibt er dunkel. Ursache: die Zellen verdoppeln
ihre Größe mit jeder Verdopplung der Entfernung (`ScLevel`), `SC_MAX_LEVEL` stand auf 15. Ab
192 m beginnt Stufe 6 mit 32 m großen Zellen: eine Zelle enthält den ganzen Raum und den
sonnigen Boden davor, ihr Direktlicht (`SC_ACCUM_DIRECT`, Punkte über die Zellfläche) und ihre
Irradiance sind das Mittel aus beidem.

Umgesetzt: `SC_MAX_LEVEL` = 3, Zellen also höchstens 8-mal so groß wie die kleinsten (4 m bei
0,5 m). Geprüft (Vulkan, Debug, 1251×720):

- Raum aus 60, 120, 200, 250, 300 und 400 m: bleibt dunkel, im Bild und in der GI-Ansicht.
- Zelltabelle: aus 400 m 12 578 von 262 144 Plätzen, keine abgewiesene Registrierung.
- Messkamera (50 m): Schritt von Bild zu Bild 0,031 → 0,021 (Hoch) und 0,019 → 0,015
  (Sehr hoch), Helligkeit 19,3 → 20,2, GI-Pass unverändert 3,1 ms.
- Room 2: unverändert (Helligkeit 146,98 statt 146,93, Schritt 0,008).
- `krom_tests` und `krom_tests --gi` grün.

Offen: Szenen mit Sichtweiten im Kilometerbereich brauchen mehr Zellen als bisher (1 km²
sichtbare Fläche sind bei 4 m rund 62 000 Zellen); `gi_settings` meldet jetzt `cells`,
`cellsRefused` und `cellCapacity`, damit das auffällt.

Nebenbefunde derselben Sitzung:
- Gizmos zitterten mit TAA (gezeichnet mit der um einen Teilpixel verschobenen Projektion).
  Behoben: `FrameConstantsResult::overlayFrameConstants` (Kamera ohne Versatz), die Gizmo-Pässe
  des Editors binden sie. Geprüft: Gizmo-Pixel stehen mit TAA still.
- Boden flimmert mit TAA bei bewegter Kamera, mit und ohne GI gleich (feine Details schwanken
  von Bild zu Bild: Streuung 0,40 mit TAA gegen 0,009 ohne). Gehört zu TAA Stufe 1, nicht zur GI;
  nicht behoben.

### Weiße Wand in Room 2: Ursachen von Flackern und Schleier (2026-12-07)

Gemessen mit einer Kopie des Release-Editors (Vulkan, 1244×722, Verlauf 23, schnelle History an),
Belichtung fest auf EV 4,5: Auto-Exposure verfälscht sonst die Zeiten nach einem Lichtwechsel.
„Langsam“ = Streuung von 16×16-Pixel-Blöcken über 20 s (von 255), „Schleier“ = Unterschied der
Wand zwischen Hin- und Rückfahrt des Würfels (1 m/s).

| In Ruhe eingefroren | langsam |
|---|---|
| nichts (mehrere Läufe) | 0,43–0,48 |
| Strahlrichtungen | 0,04 |
| Probe-Position | 0,41 |
| Zellen (direkt und indirekt) | 0,48 |

| Würfel fährt | Schleier |
|---|---|
| Stand | 5,9–6,3 |
| Gather-Strahlen ignorieren den Würfel | 0,95 |
| Zell-Strahlen zusätzlich | 0,55 |
| Stand, SSR aus | 5,9 |
| Wand matt statt Metallic 0,5 | 4,4 |

Das Flackern kommt also von den Strahlrichtungen, der Schleier zu rund 85 % von Gather-Strahlen, die
den Würfel treffen. Das Wandmaterial verstärkt ihn (`KromGiSpecularScale` dunkelt auch die
Spiegelung ab), verursacht ihn aber nicht.

Umgesetzt: solange die Kamera steht, wiederholt sich die Richtungsfolge der Probes alle 8 Bilder
(`SC_PROBE_REST_CYCLE`, `ScProbeSequenceIndex`). Langsam 0,47 → 0,06 (Vulkan; DX11 nachgemessen mit dem Endstand: 0,06, ohne Vorher-Wert); Zyklus 16:
0,11, 32: 0,25, Hammersley 16: 0,34. Bei bewegter Kamera bleibt die endlose Folge: mit Zyklus klebt
der Restfehler am Bildschirm (seitwärts 0,61 → 1,05; nur in Ruhe: 0,67). Varianten bei bewegter
Kamera nur innerhalb eines Editorlaufs vergleichen, nach jedem Start pendelt sich die GI etwas
anders ein (bis 2,5 Unterschied).

Kürzerer Verlauf mit diesem Stand (ein Editorlauf, Würfel ferngesteuert über MCP):

| Verlauf | Verzögerung gemessen | Schleier | Schritt, Würfel fährt | langsam in Ruhe |
|---|---|---|---|---|
| 23 | 0,30 s | 5,6–5,8 | 0,14 | 0,06 |
| 16 | 0,30 s | 5,7 | 0,23 | 0,09 |
| 12 | 0,30 s | 5,6 | 0,38 | 0,11 |
| 8 | 0,22 s | 4,6 | 0,70 | 0,21 |
| 5 | 0,20 s | 4,2 | 1,32 | 0,43 |

Bis 12 Bilder ändert sich der Schleier nicht (das Tempo gibt vermutlich die schnelle History vor), das Flackern
steigt aber. 23 bleibt. Von der Verzögerung sind rund 0,09 s der Messweg (Lage des Würfels im Bild
gegen die gesendete), echt also etwa 0,2 s bei 23 und 0,1 s bei 5. Auch die Schleier-Werte oben
enthalten diesen Anteil. Solange der Würfel im Bild ist (x 2,4 bis 6,1), beträgt der Unterschied nur
0,7; der große Teil entsteht, wenn er bei x < 2,4 steht, außerhalb des Bildes nahe der Öffnung.

**Bewegte Kamera (2026-12-07).** Gemessen an festen Wandpunkten (Mittel über 16×16 cm), zweite
Differenz von Bild zu Bild, ohne Vergleichsbilder: deren eigener Restfehler überdeckte in einer ersten
Reihe alle Unterschiede. Würfel außerhalb, Vulkan, ein Editorlauf:

| | Drehen 1,2°/Bild | Drehen 0,4°/Bild | Gehen 3 cm/Bild |
|---|---|---|---|
| Stand | 0,17 | 0,13 | 0,18 |
| GI nicht angewendet (anderer Lauf) | 0,03 | 0,03 | 0,09 |
| ohne Klemmung auf die schnelle History | 0,11 | 0,07 | 0,14 |
| ohne Klemmung, Verlauf 48 | 0,10 | 0,05 | 0,12 |
| GTAO und SSR aus | 0,18 | 0,13 | 0,17 |

Verlauf 48 mit Klemmung, feste Probe-Position und feste Strahlrichtungen änderten kaum etwas. Ein
großer Teil kam also von der Klemmung selbst. Umgesetzt: eng (1 Standardabweichung) nur, wo Strahlen
der Probes etwas Bewegtes treffen (Anteil im Alpha der schnellen History), sonst 3. Eigener Lauf:

| | Drehen 0,4° | Gehen | Verzögerung am Würfel | Lampe aus, halb dunkel |
|---|---|---|---|---|
| überall eng (vorher) | 0,16–0,18 | 0,21 | 0,35–0,39 s | 0,66–0,73 s |
| eng nur bei Bewegtem, sonst 3 (jetzt) | 0,09 | 0,15 | 0,34 s | 1,11 s |
| dasselbe, Verlauf 48 | 0,08 | 0,13 | 0,34 s | 1,20 s (90 %: 4,1 s) |
| nie | 0,09 | 0,14 | 0,50 s | 1,19 s |

Der Schleier (rms) streut bei gleichem Stand zwischen 5,1 und 6,5 und trennt die Varianten nicht.
Kamera und Würfel gleichzeitig bewegt: nicht auswertbar, der Würfel überdeckt das Rauschen.
Endstand DX11: 0,13 / 0,10 / 0,14.

**Flächen außerhalb des Bildes vorab erfassen (2026-12-07).** Bis zu 8192 Strahlen des Cache-Budgets gehen
pro Bild von der Kamera aus in alle Richtungen (`ScLookAround`, Trace-Kernel); getroffene Zellen werden
angelegt und wie andere Treffer im nächsten Bild aktiv. Erster Blick auf die Wand: Cache geleert, 12 s
abgewandt, dann Sprung zur Wand und Drehen. Vulkan, je zwei Editorstarts im Wechsel:

| | vorher | jetzt |
|---|---|---|
| Helligkeit wandert in 1 s, Drehen 0,4° | 3,4–3,7 | 1,2–1,3 (Endstand 1,7; DX11 1,2) |
| Helligkeit wandert in 1 s, Drehen 1,2° | 1,9–2,4 | 0,7–0,8 (Endstand 0,5; DX11 0,6) |
| zweite Differenz, Drehen 0,4° | 0,37–0,38 | 0,30–0,32 |
| zweite Differenz, Drehen 1,2° | 0,36 | 0,31–0,32 (Endstand 0,33; DX11 0,35) |

Bekannter Raum, Ruhe und Schleier unverändert. Kosten Trace/Resolve: Room 2 +0,12 ms, car +0,35 ms, Room 0
+0,37 ms. Nach dem Leeren pendelt sich die Wand von Mal zu Mal um 1 bis 2 Stufen anders ein, mit
und ohne diese Strahlen. Nicht erfasst wird, was von der Kamera aus verdeckt ist (Nachbarräume).

Offen: der Rest des Schleiers. Möglich: Raumlicht ohne bewegte Objekte und deren Anteil getrennt
mitteln. Mit etwa 6 Bildern für diesen Anteil ist grob eine Halbierung zu erwarten, kein Verschwinden.

## GI im exportierten Spiel (2026-12-09)

Bis hierher war die GI nur ein Schalter des Editors: exportierte Spiele hatten kein indirektes Licht und
sahen dunkler aus als der Editor. Jetzt:

- **Projekteinstellung.** Die Werte, die das Bild bestimmen, stehen im `rendering`-Block von
  `krom-project.json` (`ProjectRenderSettings`, `include/core/ProjectSettings.hpp`): `giEnabled`,
  `giGather` (`cascades`/`screen_probes`), `giCascadeSpacing`, `giGatherHistory`, `giStrength`,
  `giFarShadows`, `giFast`, `giAdaptiveHemisphere` und `giAdaptiveRayDivisor` (seit 2026-12-22, `doc/KONZEPT_RADIANCE_CASCADES.md`), `giQuality`, `giRayLength`, `giRayBudgetK`, `giCellSize`, `giCacheHistory`. Neue
  Projekte: GI aus. Editor: Projekteinstellungen → Rendering → „Globale Beleuchtung (GI)“.
- **editor.settings** behält nur Prüfschalter (`apply`, `finalGather`); Debug-Ansicht, Messlauf,
  GPU/CPU-Prüfung und Leeren bleiben in den Ansichtseinstellungen. Ein älteres `editor.settings` mit den
  GI-Werten übergibt sie beim Öffnen des Projekts einmal an das Projekt (`MoveEditorGiSettingsToProject`),
  danach gelten nur die Projektwerte.
- **Runtime.** `engine_surface_cache` und `engine_radiance_cascades` sind in die Wrapper-Bibliotheken
  gelinkt; `KromWrapper` registriert sie wie der Editor (nach den Kontaktschatten, vor SSR), Schalter
  `GraphicsConfig::enableGlobalIllumination` (Standard an). `KromRenderSettings.cpp` setzt die Projektwerte
  (Debug-Ansicht ausdrücklich aus: der Standard des Add-ons ist `Normal`), `TickGlobalIllumination` läuft
  nach jedem Bild (Belichtung wie im Editor), jedes Szenenladen leert den Cache.
- **`krom.h`:** `SetGlobalIlluminationEnabled`/`GetGlobalIlluminationEnabled`.
- **Qualitätsstufen:** `RenderQualityOptions::giEnabled`, nur Hoch schaltet die GI ein (Niedrig und Mittel
  aus; mit dem Nutzer abgestimmt). Projekte, die ohne GI-Schlüssel auf Hoch standen, bleiben ohne GI und
  zeigen „Benutzerdefiniert“. Der Script-Block `RenderSettings` hat kein GI-Feld (Script-ABI unverändert);
  `GetQualityLevel`/`SetQualityLevel` der Script-Dienste in Editor und Runtime berücksichtigen die GI.
- **Export:** die GI-Shader liegen in `shaders/` und gehen ohnehin mit. Der Shader-Warm-up schaltet die GI
  immer ein, damit ihre Programme auch im Cache liegen, wenn das Projekt ohne GI startet.
- **MCP:** `project_export` exportiert wie Datei → Exportieren; `gi_settings` ändert nur noch Live-Werte.
- Das Spiel hat eine Ansicht: rund 133 MB für die Radiance Cascades (Konzept, Abschnitt „Einbau“).
