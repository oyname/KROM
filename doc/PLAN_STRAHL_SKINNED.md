# Plan: Skinned Meshes in der Szenen-BVH (Phase 4)

Stand 2026-12-18, umgesetzt auf `feat/rt-skinned-shadows`.

## Ziel

Figuren mit Skelett werfen Strahl-, Kontakt- und Fernschatten in ihrer
aktuellen Pose. Vorher fehlten sie in der BVH.

## Aufbau

- **Eigene Kopie pro Figur:** Jede Skinned-Instanz (Entity, Submesh) hat eine
  Kopie ihrer BLAS und damit einen eigenen Bereich im BLAS-Pool
  (`MeshSceneBvh`, `SkinnedInstances()`).
- **GPU-Pass `SceneBvhSkin`** (`addons/scene_bvh/SkinnedBvhPass`,
  `shaders/scene_bvh_skin.hlsl`): Er bewegt zuerst die Dreiecke und passt dann
  die Boxen an, Ebene für Ebene von unten. Er läuft als erster Pass des Frames
  und nur, wenn sich eine Pose oder der BLAS-Pool geändert hat.
- **Box für die TLAS auf der CPU** (`PosedBounds`): für jeden Bone die Box
  seiner Vertices, mit dem Bone bewegt. Konservativ, ohne Vertices zu lesen.
- **Nur für Schatten** (`kSceneBvhInstanceShadowOnly`): GI-Strahlen und die
  Änderungsliste sehen die Figuren nicht. Raumhelligkeit und Einschwingen der
  GI bleiben unverändert.
- **Rückfall:** Ohne Compute oder bei fehlgeschlagenen Kernels fehlen die
  Figuren wie bisher (`MissingCasters`). Bis die Kernels bereit sind, nehmen
  Strahl-Lichter ihre Shadow-Map.

## Messung

GTX 1660, RelWithDebInfo, Game-Ansicht 1301x683, Room 2 mit einem Punktlicht,
eine rennende Figur (2 Instanzen, 55 320 Dreiecke, 130 Bones), 300 Frames:

| GPU ms | Vulkan Strahl | Vulkan Map | DX11 Strahl | DX11 Map |
|---|---|---|---|---|
| SceneBvhSkin | 0,16 | 0,16 | 0,16 | 0,15 |
| ShadowPass | – | 0,52 | – | 0,53 |
| ShadowMask | 0,90 | 0,69 | 0,71 | 0,60 |

CPU: Extraktion der Szenen-BVH 0,07–0,15 ms. Je ein Lauf pro Spalte.

Im Bild folgt der Strahl-Schatten der Pose auf beiden Backends und deckt sich
im Standbild (Vulkan) mit der Shadow-Map.

## Tests (`tests/test_gi.cpp`)

- Zufällige Posen gegen Brute Force, auch mit Gewichten, deren Summe nicht 1
  ist, und mit zu kurzer Palette; Box enthält alle Dreiecke; GI sieht nichts.
- Änderungsliste beim Wechsel von und zu „nur Schatten“.
- ECS: zwei Figuren mit demselben Mesh, Figur ohne Pose, Job-Listen, Palette.
- Beide Kernels auf WARP gegen die CPU-Referenz; Kompilieren für DX11 und Vulkan.

## Grenzen

- GI sieht die Figuren nicht.
- Der Pass läuft auch, wenn kein Licht auf `Ray` steht (0,16 ms in der Messung),
  solange die Szenen-BVH gebraucht wird und sich die Figur bewegt.
- Die Baumform bleibt die der Bind-Pose; weit abweichende Posen machen die
  Strahlen langsamer, nicht falsch.
- Dreiecke, die in der Bind-Pose keine Fläche haben, fehlen.
- Kontaktschatten (Hybrid) und Fernschatten mit Figuren sind nicht im Bild
  verglichen; mehrere Figuren und das exportierte Spiel sind nicht gemessen.
