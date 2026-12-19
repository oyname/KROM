# Plan: Strahl-Schatten für Material-Graphen mit Löchern

Stand: 2026-12-19. **Alle drei Schritte sind gebaut** (Branch
`feat/rt-material-graph-shadows`). Was gebaut und gemessen wurde, steht unter
„Umsetzung“ am Ende; der Plan darüber ist unverändert.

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

## Umsetzung (2026-12-19)

**Auswertung** (`renderer/MaterialGraphOpacity.hpp`): `EvaluateMaterialGraphOpacity`
rechnet den Graphen symbolisch durch und liefert eine von vier Antworten: geschlossen,
eine Textur mit Skalierung und Verschiebung, backen, nicht unterstützt (mit Grund).

**Schritt 1 und 2** (`AlphaMaterials`, `SceneBvh::MoveAlpha`): Auch ein konstanter Anteil
einer Textur (Mix) passt, er verschiebt nur die Schwelle. Animierte Werte werden pro Frame
mit der Zeit des Bildes neu ausgerechnet, nicht nur lineares Scrollen. Sie ändern weder
`Version()` noch die Änderungsliste; hochgeladen wird nur der Bereich zwischen der ersten
und der letzten bewegten Instanz.

**Schritt 3**: Ein Worker-Job rechnet den Graphen in eine 512 × 512-Ebene. Materialien mit
derselben Form (Farben zählen nicht) teilen sie. Bis der Job fertig ist, behält das Material
seine bisherigen Löcher. Wiederholt sich der Graph nicht mit den UVs, gilt die Ebene nur für
Meshes, deren UVs in 0 bis 1 liegen; andere bleiben geschlossen und werden gemeldet.

**Geprüft**

| Prüfung | Ergebnis |
|---|---|
| Zufällige Graphen: Strahl gegen Schatten-Shader auf WARP | 20 Startwerte, rund 27.000 Graphen, keine Abweichung |
| `CutTest`, `Map` gegen `Ray`, DX11 und Vulkan | gleiche Formen; Unterschiede nur an Kanten, auch bei A ohne Graph |
| GI-Prüfung GPU gegen CPU mit scrollenden Löchern | rund 1.200 Läufe je Backend mit 256 Strahlen, 0 Abweichungen |

Frame-Zeit mit 5.000 Instanzen, davon 100 mit Löchern über die ganze Liste verteilt
(ungünstigster Fall, fast alles wird hochgeladen), Löcher stehend gegen scrollend:

| | `scene_bvh.extract` | Frame |
|---|---|---|
| Vulkan | 0,01 → 0,29 ms | 13,47 → 13,47 ms (vom Takt begrenzt) |
| DX11 | 0,01 → 0,22 ms | 7,00 → 6,95 ms |

**Nach dem Review korrigiert**

- Die GI-Prüfung vergleicht `SceneBvh::Version()`: Umgepackte UV-Tabellen zählen mit.
- Eine entfernte Graph-Textur gilt sofort als entfernt. Alle vier Graph-Texturen haben den
  weißen Ersatz.
- Höchstens vier Graphen werden gleichzeitig gebacken, die anderen warten. Ein
  fehlgeschlagener Job wird gemeldet, das Material bleibt geschlossen.
- Ein fehlgeschlagener Upload wird vollständig wiederholt.
- „Wiederholt sich“ heißt genau ganzzahlig. Stehende und bewegte Löcher haben dieselbe
  Schwelle, auch bei winzigem Anteil der Textur.
- Nach dem Neuladen einer Texturdatei behält die alte GPU-Textur ihre alten Texel (eine
  Mip-Stufe als Kopie). Das gilt auch beim zweiten Import derselben Datei für eine andere
  Texturrolle. Beim Zerstören der GPU-Textur gibt die Pipeline die Zuordnung frei.
- Der Schlüssel einer Ebene enthält nur die Knoten, von denen die Löcher abhängen.

**Nachprüfung von f57f830**

Release-Build von `krom_tests` mit den Folgekorrekturen am 19.12.2026. Gesamtlauf
bestanden, GI 45 von 45, Cutout jeweils 7 von 7. Die Startwerte 4711, 573830, 271828,
922713 und 190926 ergaben zusammen 6.798 Zufallsgraphen. Der Vergleich prüft zusätzlich
eine Auswahl mit Unlit und Box-Projektion. Die festen Fälle für Mix bei Schwelle 1
und für einen einzelnen Texel ohne Mips prüfen alle Pixel ohne Toleranzbereich.
Die Frame-Zeiten weiter oben stammen aus der ursprünglichen Messung.

- Die GI-Prüfung speichert die Instanzen beim Abschicken der Prüfstrahlen. Damit bleibt
  auch die erste Alpha-Bewegung während der vier Frames bis zum Auslesen vergleichbar.
  Ändert sich die Instanztabelle etwa durch das Ruhe-Flag, verwirft die Prüfung den Lauf.
- Der Schlüssel nummeriert auch die benutzten Texturplätze neu. Verlinkte UV-Werte
  verdrängen die zugehörigen Vorgaben. Die Bindungen kommen weiter aus dem Original.
- Bei Mix mit Weiß bleibt ein weißer Texel auch bei Schwelle 1 sichtbar. Die schnelle
  Entscheidung für eine ganze Ebene und die Strahlen verwenden dieselbe Schwelle.
- Für die Graph-Auswertung bleibt die gewählte Mip-Stufe im Quellformat. Die Abtastung
  erfolgt an den UVs des Graphen. Auch bei großen Bildern ohne Mips kann ein konstanter
  UV-Wert so einen einzelnen Texel auswählen. Die vier Proben pro Ausgabetexel werden
  erst nach der Graph-Auswertung gemittelt.
- Pro AlphaMaterials dürfen höchstens vier Auswertungen laufen, auch nach einem Wechsel
  der Registry oder einem Release. Laufende und noch benötigte fertige Auswertungen
  reservieren je eine der 64 Ebenen. Ein Fehler oder eine Exception beendet das Warten.
- Für die Kopien der Quell-Mips aller laufenden Jobs zusammen gelten 256 MiB. Gleiche
  GPU-Handles innerhalb eines Jobs teilen die Kopie. Weitere Jobs warten, bis Platz ist.
  Ein einzelner zu großer Graph bleibt geschlossen und wird gemeldet. Die 64 fertigen
  R8-Ebenen benötigen zusammen höchstens 16 MiB. GPU-Texturen, die Original-Assets und
  Kopien für alte GPU-Handles sind im Budget der Jobs nicht enthalten.
- Fehlgeschlagene Uploads von Skinned-BVH-Daten und Instanzen werden wiederholt.
  Die GI-Prüfung liest nur nach erfolgreichem Dispatch zurück.

**Grenzen**

- Geschlossen bleiben zusätzlich: Löcher aus einer Normal Map, Animation von mehr als Ort
  und Größe einer Textur, Box-Projektion mit bewegter Textur.
- `pow(0, 0)` ist in HLSL nicht festgelegt. Löcher, die daran hängen, können abweichen.
- Eine gebackene Ebene hat 512 × 512 Texel; feinere Muster werden gemittelt.
- Negative Faktoren, bei denen die Textur noch entscheidet, und Parameter, die keine Zahl
  sind, werden gemeldet; das Material bleibt geschlossen.
- R8-Ebenen setzen Alpha in 0 bis 1 voraus. Bei negativem Faktor kann eine einzelne
  RGBA16F-Textur auch außerhalb dieses Bereichs ein eindeutiges Ergebnis liefern.
  Dafür werden die tatsächlichen Alpha-Grenzen geprüft. Nicht darstellbare Fälle bleiben
  geschlossen und werden gemeldet.
- UVs dürfen 0 bis 1 um 0,0001 überschreiten (0,05 Texel einer Ebene).
