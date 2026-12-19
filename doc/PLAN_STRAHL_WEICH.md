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
   Der Strahl liefert den nächsten Treffer, nicht irgendeinen: Die Breite des
   Halbschattens hängt vom Abstand des Schattenwerfers ab. Harte Schatten enden
   beim ersten Treffer.
2. **ShadowDenoiseBlur** (`shadow_denoise.hlsl`): Filter so breit wie der
   Halbschatten (höchstens 40 Pixel), nur auf derselben Fläche und nur über
   Pixel, deren Kanal dasselbe Licht enthält. Pixel ohne Unterschied in der
   Umgebung bleiben unverändert.
3. **ShadowDenoiseResolve**: zweiter, halb so breiter Filter, dann Mischung mit
   dem umprojizierten Verlauf (mindestens 10 % neues Bild). Der Verlauf wird auf
   den Wertebereich der Nachbarpixel begrenzt, damit bewegte Figuren nicht
   nachziehen. Schreibt Verlauf, Tiefe mit Bildzahl und `ShadowMask` zusammen.

**Lichter in einem Kanal:** `ShadowPenumbra` trägt pro Pixel und Kanal die Nummer
des Lichts (bis 8 pro Kanal, danach wiederholt sie sich) und die Breite
(`shadow_penumbra_code.hlsl`). Map- und harte Strahl-Lichter haben den Wert 0
und werden weder gefiltert noch als Nachbarn benutzt.

**Wann der Verlauf gilt:** pro Ansicht (`RenderViewKey`, auch für Offscreen-
Ansichten, auch wenn nur eine Textur angegeben ist) und höchstens 8 Bilder
Pause. Wechseln die weichen Lichter eines Kanals, beginnt er neu. Darüber hinaus
entscheidet jeder Pixel pro Kanal: Der Verlauf merkt
sich Lichtnummer und Bildzahl (bis 7) und zählt nur, wenn dort dasselbe Licht
stand und die vorige Tiefe dieselbe Fläche zeigt; das deckt auch Kameraschnitte
ab. Die Lichtnummer folgt dem Rang der Entity im Kanal, nicht der Reihenfolge der
Liste. Ein kurzer Verlauf wird als Mittel seiner Bilder gewichtet statt mit 10 %.
Mit MSAA rechnet der Entrauscher wie die Maske mit der Position von Sample 0; der
Verlauf behält den Versatz, mit dem er geschrieben wurde, auch wenn die MSAA-Stufe
wechselt.

**Ohne Entrauscher** gibt es nie einen einzelnen Strahl: Alles, was direkt
schattiert (transparente Materialien, Ansichten ohne Maske), nimmt vier Strahlen
mit stehendem Muster. Dasselbe gilt für die Maske, solange die Entrausch-Shader
im Hintergrund kompilieren oder wenn sie oder die MRT-Pipeline fehlen. Der
Opaque-Pass liest die Maske erst, wenn Resolve sie geschrieben hat; scheitern
Ziele oder Puffer, schattiert er selbst. Überlappen sich mehr als vier Strahl-
Lichter, entfällt die Maske für die Ansicht. Ohne weiches Strahl-Licht gibt es
die beiden Zusatz-Pässe nicht.

## Messung

GTX 1660, 1301×659, ein Punktlicht, eine laufende Figur, Lichtgröße 0,1,
GPU-Zeit in ms (Mittel über 300 Bilder):

| | ShadowMask | Blur | Resolve | Summe | vorher (PR 146) | hart |
|---|---|---|---|---|---|---|
| Vulkan | 1,51 | 0,31 | 0,41 | 2,23 | 1,79 | 0,86 |
| DX11 | 1,32 | 0,34 | 0,33 | 1,99 | 1,39 | 0,78 |

- Nächster statt erster Treffer kostet 0,29 ms (Vulkan) und 0,26 ms (DX11) in
  der Maske. fxc braucht dafür praktisch gleich lang (3,1 statt 3,0 s).
- Resolve ist teurer, weil der Verlauf pro Pixel gegen die vorige Tiefe geprüft
  wird. Die Tiefe belegt zusätzlich zwei RG32F-Ziele (rund 14 MB).
- Zwei weiche Strahl-Lichter: 3,80 ms (Vulkan) und 3,78 ms (DX11) in Summe, mit
  eingeschaltetem Debug-Layer gemessen.
- Vulkan mit Synchronisationsprüfung: keine Meldung der Schatten-Pässe. Mit der
  alten Barriere waren es rund 5000 READ_AFTER_WRITE.

## Grenzen

- Sehr großes Licht (1 m), bewegter Schatten, ohne TAA: ein schwaches
  Punktmuster kann bleiben.
- Bewegte Schattenwerfer haben keine Bewegungsvektoren; nur die Begrenzung des
  Verlaufs hält den Schatten nach.
- Mehr als 8 weiche Lichter in einem Kanal wiederholen ihre Nummer; stoßen zwei
  mit gleicher Nummer aneinander, mischt der Filter sie.
- Ohne Maske bleibt bei großem Licht ein stehendes Punktmuster (vier Strahlen).
- Nicht geprüft: transparentes Material im Bild (der Editor legt keines an, der
  Pass rechnet wie ohne Maske), schnelle Kamerafahrten, Offscreen-Ansichten im
  Bild, exportiertes Spiel.

`frame_stats` (MCP) zeigt `shadowMask.denoised` und `shadersCompiling`. Vor
jeder Messung abwarten, bis `shadersCompiling` false und `rayLights` > 0 ist.
