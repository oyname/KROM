# Plan: Strahl-Schatten für Punkt- und Spotlichter (Phase 2)

Stand: 2026-12-17, Zweig `feat/rt-point-shadows` von `main` 49f7d57.
Roadmap-Phase 2: „Experimentelle Punktlichtschatten über Forward+ für opake Geometrie“.

## Ziel

Punkt- und Spotlichter können ihren Schatten statt aus der Shadow Map aus einem
Strahl durch die Szenen-BVH holen. Ein Punktlicht braucht dann keine sechs
Cube-Seiten im Atlas mehr, und der Schatten hat keine Texel, kein Acne und kein
Peter-Panning.

Entscheidungen des Users:

- Schalter **pro Licht** im Inspector: `Verfahren` = Map / Strahl (Standard Map).
- **Punkt und Spot.** Gerichtete Lichter bleiben immer bei Map.

## Umsetzung

- `ShadowSettings::method` (`ShadowMethod::Map`/`Ray`), gespeichert als
  `shadowMethod` (fehlt in alten Szenen = Map).
- `ShadowTechnique::RayTraced`: `ChooseShadowTechnique(light, rayTracingAvailable)`.
  Verfügbar heißt (pro View, `ShadowRayTracingAvailable`): Compute-Backend und
  Forward+ (`ShadowRayState::capable`), und die `SceneBvhFrameData` **dieses
  Views** ist brauchbar (`ShadowRayBvhUsable`: hochgeladen, TLAS nicht leer,
  alle vier Puffer da, kein Schattenwerfer wartet noch auf seine BLAS).
  Sonst nimmt das Licht in diesem View seine Shadow Map, es gibt also kein Bild
  ohne Schatten (Vorschau-Views ohne BVH, veraltete oder freigegebene BVH,
  fehlgeschlagener Upload, BLAS im Bau).
- Reihenfolge: Mit `ShadowFeatureConfig::sceneBvh` hängt das Shadow-Feature von
  `krom-scene-bvh` ab, die BVH-Extraktion läuft also im selben View vorher.
- Bedarf (`scene_bvh::User::Shadows`): Jede Extraktion notiert den neuesten
  Frame, ein View mit Ray-Licht zusätzlich `requestFrame` (ODER über die Views,
  nie überschreiben). Die BVH bleibt, solange der letzte Bedarf höchstens
  `kShadowRayRequestHoldFrames` (2) Frames alt ist. Ein View ohne Ray-Licht
  (Materialvorschau) löscht den Bedarf der Hauptansicht nicht mehr.
- Extraktion: Strahl-Lichter bekommen keine Views und keine Atlas-Kachel. Sie
  durchlaufen die gleiche Empfänger-Prüfung wie Map-Lichter (`rayTraceActive`)
  und zählen gegen `maxShadowLights`, aber nicht gegen `maxShadowViews`.
- Die Szenen-BVH wird nur gebaut, solange ein Licht `Ray` will
  (`scene_bvh::User::Shadows`).
- GPU-Eintrag (`GpuShadowLightData`): `viewCount 0`, `params.w = TLAS-Knotenzahl`.
  `shadowBufferLightCount/ViewCount` zählen jetzt die wirklich geschriebenen
  Einträge (vorher die Requests; Requests ohne Views hätten den Shader über das
  Pufferende lesen lassen).
- Shader (`KROM_SHADOW_RAY`, `ShaderVariantFlag::ShadowRay`): ein Any-Hit-Strahl
  (`TraceShadow`) vom Punkt (Normalen-Offset 0.01 + 0.001 · Kameraabstand) zum
  Licht, der 0.1 vor dem Licht endet (wie die Near-Plane der Shadow Maps, damit
  ein Lampenschirm um das Licht nicht alles verschattet). Harter Schatten mal
  `strength`. Die BVH liegt in den Material-Passes auf t24–t27
  (`BufSRVSlots::SceneBvhTlasNodes`, Vulkan 88–91, `KROM_SCENE_BVH_HIGH_SLOTS`).
- Mit Shadow-Mask (Standard an) verfolgt der Mask-Pass die Strahl-Lichter
  (eigene Pipeline `shadow_mask_ray`, erst beim ersten Strahl-Licht kompiliert),
  der Opaque-Pass liest die Mask. Ohne Mask (oder nur Strahl-Lichter, dann gibt
  es keinen Atlas und keinen Mask-Pass) trägt der Opaque-Pass die Variante. Der
  Transparent-Pass trägt sie immer.
- Ohne die Variante (noch am Kompilieren) bleibt ein Strahl-Licht für diese
  Frames ohne Schatten, nie mit einem falschen View.

## Grenzen (bewusst, experimentell)

- Skinned Meshes: seit Phase 4 in der BVH (doc/PLAN_STRAHL_SKINNED.md); GI sieht sie nicht.
- Alpha-Masken zählen als undurchsichtig.
- (Überholt durch `PLAN_STRAHL_WEICH.md`: Light Size macht sie weich.)
- Nur harte Schatten; Filter und Light Size gelten für `Ray` nicht, Bias und
  Normal Bias ebenfalls nicht.
- Nur Haupt-Views haben die BVH; in anderen Views (Vorschau) nehmen Strahl-Lichter
  ihre Shadow Map.
- Solange die `KROM_SHADOW_RAY`-Variante eines Materials noch kompiliert, ist ein
  Strahl-Licht dort für diese Frames ohne Schatten (wie bisher bei PCSS/Mask).

## Tests

- `Shadow extraction: ray-traced point/spot lights take no atlas tile`
- `Forward+ KROM_SHADOW_RAY variants and mask pass compile` (DX11, Vulkan)
- Serialisierung: `shadowMethod` im Szenen-Round-Trip.

## Messung (2026-12-17, Vulkan, Room 0, Kamera vom User, 2 Punkt- + 4 Spotlichter)

| | Map | Strahl |
|---|---|---|
| Shadow-Views | 20 | 4 (nur Sonne) |
| ShadowPass | 0,34 ms | 0,13 ms |
| ShadowMask-Pass | 0,88 ms | 0,94 ms |
| Schatten zusammen (mit Mask, Standard) | 1,22 ms | 1,07 ms |
| ohne Mask: MainOpaquePass | 2,27 ms | 3,24 ms |

Ohne Mask ist der Strahl im Opaque-Pass teurer (MSAA 2x, Überzeichnung): der
Mask-Pfad ist der richtige.

Bild: Formen gleich, Kanten hart statt gefiltert. Ein Unterschied: Ein Würfel
0,15 m neben „Point Light“ wirft mit Strahl einen großen Schatten, die Cube-Map
verliert ihn. Mit dem Licht 0,5 m weiter weg sind beide gleich.

Fehler unterwegs: Strahl-Lichter bekamen im GPU-Eintrag Mask-Kanal -1, der
Mask-Pass übersprang sie (keine Schatten bei eingeschalteter Mask). Behoben.

Zweiter Fehler (vom User gefunden, betrifft Map und Strahl): Die Shadow-Mask
hat 4 Kanäle; Lichter, deren Reichweiten sich überschneiden, brauchen eigene.
In Room 0 belegen die Sonne und „Spot Light 2“ (Reichweite 120,9) je einen
ganzen Kanal, für fünf lokale Lichter blieben zwei. Ein Licht ohne Kanal verlor
seinen Schatten ohne Meldung, je nach Kamera und Reichweite. Jetzt markiert die
Extraktion die Mask als unvollständig (`ShadowFrameData::maskChannelsComplete`),
der Mask-Pass fällt für diesen View aus und der Opaque-Pass rechnet alle Schatten
selbst. Test: `Shadow mask: a light without a channel marks the mask incomplete`.

## Review-Korrekturen (2026-12-18, Codex-Review, statisch)

1. **Primäres Ray-Licht ohne Views** (bestätigt): Die globalen Atlas-Konstanten
   (`shadowCascadeCount`, `shadowTexelSize`, Bias) kamen vom ersten Request; war
   das ein Strahl-Licht, war der Atlas für alle Map-Lichter aus. Jetzt vom ersten
   Request mit Views (`ShadowFeature.cpp`, `Contribute`). Dazu: Die Legacy-Arrays
   (`shadowLightMeta/Extra`, Filter) waren nach Request-Position gefüllt; ein
   Strahl-Licht ließ eine Null-Zeile (= Licht 0 ohne Views) stehen, die
   `shadow_csm_lookup.hlsl` (GI) als „kein Schatten“ für Licht 0 las. Jetzt
   enthalten sie nur Lichter mit Views, `shadowLightCount` zählt diese.
2. **Bedarf pro Feature statt pro Frame** (bestätigt, auch die Reihenfolge: die
   BVH-Extraktion lief per Topo-Sortierung vor der Shadow-Extraktion): siehe
   „Bedarf“ oben.
3. **Veraltetes `bvhReady`** (bestätigt): `bvhReady` entfällt, die Wahl hängt an
   der BVH des Views.
4. **Vulkan: 28 Storage-Buffer pro Stufe** (bestätigt; UAVs sind dort auch
   Storage-Buffer, Compute 36): Das Layout deklariert nur t0–t15 (alle Stufen)
   und t24–t27 (nur Fragment), `BufSRVSlots::IsDeclared`; t16–t23 bekommen
   keinen Write. Pro Stufe wieder höchstens 20 (Fragment) bzw. 24 (Compute).
   `VulkanDevice` meldet ein Überschreiten von
   `maxPerStageDescriptorStorageBuffers` / `maxDescriptorSetStorageBuffers`.
5. **Strahl** (bestätigt): erst Ursprung verschieben (Offset höchstens ein
   Viertel des Lichtabstands), dann Richtung und Länge vom neuen Ursprung.
6. **`rayFailed`** (bestätigt): Ohne Ray-Mask-Pipeline fällt der Mask-Pass für
   den View aus (der Opaque-Pass verfolgt die Strahlen), Fehler pro MSAA-Variante.
7. **DX11** (bestätigt): `BeginRenderPass` löst t0–t27.
8. **Puffergrenze** (bestätigt): `EnsureStructuredBuffer` kappt die Reserve bei
   `GetMaxShaderBufferBytes` und scheitert darüber (dann Rückfall Map), wie der
   Meshlet-Pool.
9. **`maxShadowViews == 0`** (bestätigt): bricht nicht mehr ab, Strahl-Lichter
   bleiben, Map-Lichter fallen aus dem View-Budget.
10. **Probe-Hash** (bestätigt: Probe-Captures kopieren die Hauptansicht samt
    Depth-Prepass, haben also die BVH): `shadowMethod` geht in den Hash, nur wenn
    nicht Map (alte Bakes behalten ihren Hash).
11. **BLAS im Bau** (bestätigt): `MeshSceneBvh::BuildingShadowCasters()`; ein
    View nimmt Strahl-Schatten erst bei 0.
12. **Basisshader unter Ray-Key** (bestätigt, nur bei fehlgeschlagener
    Varianten-Kompilierung, betraf auch PCSS/Mask): Dann bleibt die
    Hauptvariante des Materials, nie der nackte Basisshader.
13. **Synchrones Kompilieren** (teilweise): Nur noch die Variante mit der
    Sample-Zahl des Views; synchron bleibt es wie bei den übrigen Mask-Pipelines.
14. **Transparent** (nur Kopplung, kein Fehler): Beide Passes binden die BVH
    jetzt direkt aus den `ShadowFrameData` des Frames und lösen die Slots ohne
    Strahl-Licht.

Tests: `Shadow extraction: ray-traced point/spot lights take no atlas tile`
(Rückfall bei veralteter/fehlender BVH und ohne Compute, `maxShadowViews 0`,
Ablauf des Bedarfs), `Shadow ray request: other views do not cancel it`
(Vorschau vor/nach der Hauptansicht über mehrere Frames, Abhängigkeit),
`Shadow frame constants: ray light first keeps the atlas constants`,
`Light shadowMethod: old scenes Map, values clamped`. Ein WARP-Bildtest fehlt
noch (die Testgeräte haben keine Szenen-BVH-Pipeline).
