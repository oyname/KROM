# Plan: Strahl-Schatten für Material-Graphen mit Löchern

Stand: 2026-12-18. **Nur Plan, nichts gebaut.** Grundlage: `main` mit PR #143 und
PR #144. Jeder Schritt beginnt erst nach Freigabe durch den Nutzer.

## Ziel

Ein alpha-getestetes Material mit Material-Graph wirft mit Strahlen denselben Schatten
wie mit der Shadow Map. Heute gilt es für Strahlen als geschlossen, sobald der Graph die
Deckkraft oder ihre UVs ändert (Warnung „its material graph changes the opacity or the
texture coordinates“). Das betrifft alle Strahlen durch die Szenen-BVH, also auch GI und
Fernschatten.

Testszene: `CutTest`, Szenen `Map` und `Ray`, Materialien A bis F.

## Wo es hakt

Der Strahl kennt pro Instanz (`GpuBvhInstance`, 144 Byte) eine Alpha-Ebene, eine Schwelle,
eine UV-Skalierung und eine UV-Verschiebung. `AlphaMaterials::Evaluate` füllt diese Werte
bisher nur für Materialien ohne wirksamen Graphen.

| Material | Was der Graph tut | Passt in die vorhandenen Werte? |
|---|---|---|
| B | Textur-Knoten, Kachelung 2 × 2 | ja, Skalierung 2 |
| C | Vektor-Knoten als UV-Skalierung | ja, Skalierung aus dem Graphen |
| E | wie B, Unlit | ja |
| F | Textur-Knoten mit Scrollen | ja, aber die Verschiebung ändert sich pro Frame |

Der erste Vorschlag war, jeden Graphen in eine fertige Alpha-Textur zu rechnen. Für alle
vier Testmaterialien ist das unnötig: Ihre UVs sind nur skaliert und verschoben. Das lässt
sich genau ausrechnen, ohne neue Textur und ohne Änderung am Strahl-Shader.

## Schritt 1: Feste UV-Rechnung (B, C, E)

Neue CPU-Funktion neben `EvaluateMaterialGraphCutout` (`src/renderer/MaterialGraphCutout.cpp`).
Sie beantwortet zwei Fragen:

1. **Woher kommt das Alpha?** Vom Ausgang rückwärts bis zu genau einer Textur. Knoten, die
   das Alpha nur durchreichen, sind erlaubt (Umkehren, Begrenzen, Multiplizieren mit einer
   Farbe).
2. **Mit welchen UVs?** Als `Skalierung * Mesh-UV + Verschiebung + Scrollen * Zeit`, je
   Achse. Konstanten, UV-Knoten, Addieren, Subtrahieren und Multiplizieren mit einer
   Konstanten bleiben in dieser Form.

Geht beides auf, liefert `Evaluate` die Ebene dieser Textur mit den berechneten UV-Werten.
Sonst bleibt das Material geschlossen und wird wie bisher einmal gemeldet.

- Graph-Texturen finden über `AssetRegistry::FindTextureByGpuTexture` (PR #144) zu ihren
  Texeln.
- Box-Projektion mit zusätzlicher Skalierung im Graphen bleibt geschlossen: Die UV-Felder
  der Instanz sind dort schon mit der Kachelgröße belegt.
- Keine GPU-Kosten, kein Speicher pro Instanz, keine neue Shader-Variante.

**Fertig, wenn:** B, C und E in `Ray` ausgeschnitten sind wie in `Map` (DX11 und Vulkan),
`krom_tests` grün. Neuer Test: Für eine Reihe von Graphen stimmt die CPU-Rechnung mit
`pbr_material_graph.hlsl` auf WARP überein.

## Schritt 2: Scrollen (F)

Die Verschiebung wird pro Frame neu gesetzt, mit derselben Zeit wie im Bild
(`timeData.x`). Zwei Dinge dürfen dabei nicht passieren:

- **Keine Änderungsmeldung an die GI.** `SceneBvhChangeKind::Appearance` heißt dort „Licht
  ringsum ist neu“. Jeden Frame gemeldet, käme der Radiance Cache um das Objekt nie zur
  Ruhe.
- **Kein Neuaufbau der Instanzliste.** Eine ruhende Szene überspringt ihn heute; ein
  scrollender Zaun darf das nicht aufheben.

Deshalb bekommt `SceneBvh` einen eigenen Weg, der nur die UV-Verschiebung der betroffenen
Instanzen überschreibt. Danach wird der Instanz-Puffer hochgeladen (144 Byte je Instanz).
Szenen ohne animierte Löcher kosten nichts.

**Fertig, wenn:** F in `Ray` und `Map` zur gleichen Zeit den gleichen Schatten wirft, die
Änderungsliste bei ruhender Szene leer bleibt und die Frame-Zeit in einer großen Szene vorher
und nachher gemessen ist.

## Schritt 3: Alles Übrige backen (erst bei Bedarf)

Graphen, die Alpha wirklich rechnen (zwei Texturen mischen, Maske, verzerrte UVs), passen
nicht in Schritt 1. Für sie kann der Graph einmal in eine 512 × 512-Ebene gerechnet werden.
Vorschlag: auf der CPU in einem Worker-Job. Der CPU-Strahl und die GPU/CPU-Prüfung der GI
lesen dieselben Texel, und es ist kein zusätzlicher Render-Pass nötig.

Grenzen:

- Die Ebene deckt UV 0 bis 1 ab und wiederholt sich. Das stimmt nur, wenn sich auch der
  Graph so wiederholt oder das Mesh in diesem Bereich bleibt.
- Animierte Graphen müssten laufend neu gebacken werden. Sie bleiben geschlossen.

Ich empfehle, das erst zu bauen, wenn ein echtes Material es braucht. Die Warnung im Log
nennt jedes betroffene Material.

## Bleibt geschlossen

- Löcher, die von der Position in der Welt abhängen
- Materialien mit eigenem Schatten-Shader
- Block-komprimierte Alpha-Texturen

Nicht Teil dieses Plans: die dünnen Linien an den Flächenrändern. Sie erscheinen in beiden
Verfahren und sind nicht untersucht.

## Ablauf

Ein PR für Schritt 1, danach einer für Schritt 2. Das Bild der Shadow Map bleibt in beiden
unverändert.

| Risiko | Vorkehrung |
|---|---|
| CPU-Rechnung und Shader laufen auseinander | Test gegen WARP mit denselben Graphen |
| Ein Graph wird fälschlich als einfach erkannt | Im Zweifel geschlossen und gemeldet, wie heute |
| Zeitversatz zwischen Bild und Schatten (F) | Eine gemeinsame Zeitquelle; Vergleich `Map` gegen `Ray` |
