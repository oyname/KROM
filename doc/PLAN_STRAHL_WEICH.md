# Weiche Strahl-Schatten mit Entrauschen (Phase 5)

Punkt- und Spotlichter mit `ShadowMethod::Ray` werfen weiche Schatten: am
Kontakt scharf, mit dem Abstand zum Schattenwerfer weicher. Die Breite bestimmt
`ShadowSettings::lightSize` („Light Size“, Durchmesser in Metern), dieselbe
Größe wie bei PCSS. 0 = harter Schatten wie bisher, ohne Entrauschen.

Vorhandene Strahl-Lichter werden durch den Standardwert 0,1 leicht weich.

## Ablauf

1. **ShadowMask** (`pbr_forward_plus.ps.hlsl`): ein Strahl pro Pixel zu einem
   zufälligen Punkt einer Scheibe um das Licht, jedes Bild ein anderer. Neben
   der Maske entstehen Halbschatten-Breite pro Kanal (`ShadowPenumbra`) und
   Tiefe mit Flächennormale (`ShadowSurface`). Das Ende des Strahls liegt
   mindestens 0,1 m bzw. den Lichtradius vor dem Licht.
2. **ShadowDenoiseBlur** (`shadow_denoise.hlsl`): Filter so breit wie der
   Halbschatten (höchstens 40 Pixel), nur auf derselben Fläche. Pixel ohne
   Unterschied in der Umgebung bleiben unverändert.
3. **ShadowDenoiseResolve**: zweiter, halb so breiter Filter, dann Mischung mit
   dem umprojizierten Verlauf (10 % neues Bild). Der Verlauf wird auf den
   Wertebereich der Nachbarpixel begrenzt, damit bewegte Figuren nicht
   nachziehen. Schreibt Verlauf und `ShadowMask` zusammen.

Map-Lichter und harte Strahl-Lichter in derselben Maske filtert der Entrauscher
nicht. Der Verlauf liegt pro Ansicht und gilt nach mehr als 8 Bildern Pause
nicht mehr. Ohne weiches Strahl-Licht gibt es die beiden Zusatz-Pässe nicht.

Ohne Maske (abgeschaltet, zu viele überlappende Lichter, MRT fehlt) rechnet der
Opaque-Pass vier Strahlen pro Pixel mit stehendem Muster und ohne Entrauschen.

## Messung

GTX 1660, 1301×683, ein Punktlicht, eine laufende Figur, Lichtgröße 0,1,
GPU-Zeit in ms (Mittel über 300 Bilder, je ein Lauf):

| | ShadowMask | Blur | Resolve | Summe | hart (Phase 4) |
|---|---|---|---|---|---|
| Vulkan | 1,34 | 0,28 | 0,17 | 1,79 | 0,90 |
| DX11 | 0,97 | 0,25 | 0,17 | 1,39 | 0,71 |

Ein früherer Vulkan-Lauf mit fast gleichem Stand ergab 1,65 ms in Summe.

## Grenzen

- Sehr großes Licht (1 m), bewegter Schatten, ohne TAA: ein schwaches
  Punktmuster kann bleiben.
- Bewegte Schattenwerfer haben keine Bewegungsvektoren; nur die Begrenzung des
  Verlaufs hält den Schatten nach.
- Nicht geprüft: mehrere Strahl-Lichter zugleich, Map- und Strahl-Lichter in
  einer Maske im Bild, schnelle Kamerafahrten, exportiertes Spiel.

`frame_stats` (MCP) zeigt `shadowMask.denoised` und `shadersCompiling`. Vor
jeder Messung abwarten, bis `shadersCompiling` false und `rayLights` > 0 ist.
