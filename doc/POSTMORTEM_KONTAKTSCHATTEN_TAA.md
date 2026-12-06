# Post Mortem – Bodenflimmern unter TAA durch die Kontaktschatten

6. Dezember 2026

## Kurzfassung

Mit TAA Stufe 1 flimmerte in der Szene `car` der Karoboden, sobald sich die
Kamera bewegte – besonders bei flachem Blick über den Boden mit tief
stehender Sonne. Zusätzlich flackerte das Kamera-Gizmo im Editor.

Die Ursache war nicht TAA und auch nicht die Surface-Cache-GI, denen das
Flimmern nacheinander zugeschrieben wurde, sondern die **Kontaktschatten**
(Screen-Space-Schatten der Sonne). Sie verglichen jeden Strahlpunkt mit der
Tiefe in der *Mitte* des Pixels, in den er fiel. Bei flachem Blick deckt ein
Pixel viele Meter Boden ab; der Boden verschattete sich dadurch selbst,
abhängig von der Lage innerhalb des Pixels. Ohne TAA stand das Muster still
(ein dunkles Band vor dem Horizont, das niemand als Fehler erkannte). TAA
verschiebt die Abtastung jedes Bild um einen Teilpixel – damit sprang das
Muster jedes Bild, und das Klippen des TAA-Verlaufs verhinderte, dass es sich
ausmittelte.

Das Kamera-Gizmo flackerte aus einem eigenen Grund: Es wurde zweimal
gezeichnet, und unter TAA kämpften beide Fassungen um die Tiefe.

Beides ist mit PR #93 behoben. Nach der Korrektur wirkte auch der Raum in
`car` deutlich ruhiger (Eindruck des Nutzers, nicht gemessen).

## Symptome

- Karoboden flimmert bei Kamerafahrt mit TAA; ohne TAA nicht.
- Eindruck „TAA verschmiert und schärft wieder nach“.
- Kamera-Gizmo flackert mit TAA auf der ganzen Fläche, nicht nur an Kanten.
- Unbemerkt schon vorher: dunkles, an der Kante körniges Band auf dem Boden
  vor dem Horizont, auch ohne TAA.

## Verlauf der Suche

1. **Zuerst dem GI zugeschrieben.** Das Flimmern im Raum von `car` wurde als
   GI-Rauschen untersucht (`doc/PLAN_GI.md`). TAA halbierte es, mehr nicht.
2. **Dann TAA.** Erste Messung mit Einzelbildern im Abstand von Zehntelsekunden
   und Kamerasprüngen per `camera_set` zeigte Schärfeschwankungen. Diese
   Messung war irreführend: `camera_set` braucht mehrere Bilder, die Kamera
   stand also abwechselnd still und sprang – das Pumpen kam vom Messaufbau.
3. **Messwerkzeug gebaut.** `screenshot` bekam `cameraStep`: Die Kamera wird
   nach jedem Bild um einen festen Schritt bewegt, die Bildfolge besteht aus
   echten aufeinanderfolgenden Bildern bei gleichmäßiger Fahrt.
4. **TAA-Varianten ohne Wirkung.** Bei gleichmäßiger Drehung war das TAA-Bild
   bewegungskompensiert sogar ruhiger als ohne TAA. Varianten des Resolves
   (bilinearer statt Catmull-Rom-Verlauf, Reprojektion mit und ohne
   Tiefen-Dilatation wie Unreal, gefiltertes aktuelles Bild, Min/Max-Box,
   höheres Gewicht, MSAA 1 statt 2) änderten am Flimmern nichts.
5. **Der entscheidende Schritt: stehende Kamera, Zeilenmittel.** Bei
   Seitwärtsfahrt bleibt jede Bodenzeile gleich weit weg; ein ruhiges Bild hat
   also in jedem Bild dieselben Zeilenmittel. Mit TAA schwankten sie **auch
   bei stehender Kamera** (bis ±12 Stufen), ohne TAA gar nicht. Die Bewegung
   war also nicht die Ursache, sie machte es nur sichtbar.
6. **Einzeln abschalten.** Jitter aus: ruhig. Verlauf-Klippen aus: ruhig. Also
   ändert schon der Teilpixel-Versatz das Bild stärker, als die
   3×3-Nachbarschaft abdeckt – ein Zeichen für Unterabtastung irgendwo im
   Shading.
7. **Debug-Ansichten einzeln.** Normalen, N·L und IBL ruhig; direktes Licht
   und vor allem die Schatten-Ansicht unruhig. Erster Verdacht Schattenakne –
   aber Bias, Normal-Bias, Filter, Schattendistanz und Auflösung änderten
   nichts. Nur ein höherer Sonnenstand half. Ein Merkmal, das von der
   Schattenmap unabhängig ist, aber vom Sonnenstand abhängt: **Kontaktschatten
   aus → ruhig.**

## Ursache

`ContactShadowPass` läuft vom sichtbaren Punkt Richtung Sonne über den
Tiefenpuffer. Für jeden Strahlpunkt `S` wurde der Pixel bestimmt, in den er
fällt, und dessen Tiefe *in der Pixelmitte* rekonstruiert. Lag diese näher als
`S`, galt `S` als verdeckt.

Bei Augenhöhe 0,8 m und Blick knapp über den Boden ändert sich die Tiefe
innerhalb eines Pixels um viele Meter. Der Strahlpunkt liegt dicht über dem
Boden (Sonne 10° hoch), die Pixelmitte aber kann deutlich näher liegen – der
Boden erscheint „vor“ dem Strahl und verschattet sich selbst. Ob das
passiert, hängt davon ab, wo im Pixel der Strahlpunkt landet.

Ohne TAA ist diese Lage fest: Das Ergebnis ist ein stehendes, dunkles Band mit
körniger Kante. Mit TAA verschiebt sich die Abtastung jedes Bild um bis zu
einen halben Pixel; das Band springt um ganze Zeilen. Der TAA-Resolve klippt
den Verlauf auf die Farben der 3×3-Nachbarn des aktuellen Bildes; weil sich
die ganze Nachbarschaft gleichzeitig ändert, liegt der Mittelwert außerhalb
dieser Box, der Verlauf wird jedes Bild verworfen, und das Springen bleibt
sichtbar.

**Kamera-Gizmo:** Das Kamera-Modell (`LAYER_EDITOR_GIZMO_DEPTH`) wurde von den
Szenen-Passes mitgezeichnet (mit Teilpixel-Versatz, durch TAA und Tonemap)
und danach noch einmal im Gizmo-Pass ohne Versatz, mit Tiefentest gegen seine
eigene, versetzte Tiefe. Ohne TAA waren beide Tiefen gleich; mit TAA gewann
pro Pixel und Bild mal die eine, mal die andere, unterschiedlich helle Fassung.

## Lösung (PR #93)

- `addons/contact_shadow/ContactShadowPass.cpp`: Die Szenentiefe wird von der
  Pixelmitte zur genauen Lage des Strahlpunkts fortgesetzt (`SceneDepthAt`).
  Die Steigung je Achse ist die kleinere der beiden einseitigen Differenzen zu
  den Nachbarpixeln, damit nie über eine Tiefenkante gegriffen wird; Himmel
  zählt nicht als Nachbar. Für Ebenen ist das exakt.
- `addons/forward/ForwardFeature.cpp`: Die Szenen-Passes lassen
  `LAYER_EDITOR_GIZMO_DEPTH` aus; das Kamera-Modell zeichnet nur noch der
  Gizmo-Pass.
- `app/KromEditorAppMcp.cpp`: `screenshot` `cameraStep` (in `doc/MCP.md`).

## Messwerte

DX11 Debug, GTX 1660, Szenenansicht 633×523, MSAA 2, TAA an, Kontaktschatten
an. Maß: Standardabweichung der Zeilenmittel im Bodenstreifen über 24
aufeinanderfolgende Bilder (stehend) bzw. mittlerer Schritt von Bild zu Bild
(Fahrt).

| Kamera | vorher | nachher | Kontaktschatten aus |
|---|---|---|---|
| stehend | 2,10 (größte Zeile 12,2) | 0,01 (0,12) | 0,01 |
| seitwärts 0,05 m/Bild | 2,94 | 0,10 | 0,10 |
| vorwärts 0,05 m/Bild | 2,97 | 0,07 | 0,07 |

Ohne TAA seitwärts: 0,05. Kamera-Gizmo (stehend, 16 Bilder): Abweichung je
Pixel 1,32 → 0,056, Pixel über 4 Stufen 10,3 % → 0 %. Kontaktschatten wirken
an echten Kontakten weiter (Säulenfuß). `ContactShadowTrace`: 0,17 ms bei
633×523.

## Was offen bleibt

- TAA Stufe 1 macht das Bild bei Verschiebung der Kamera weicher (Schärfe
  0,40–0,59 gegenüber ohne TAA, bei Drehung 0,65–0,69). Das ist für TAA ohne
  Motion Vectors normal und gehört zu Motion Vectors / TSR.
- Nicht gemessen: ob das zuvor dem GI zugeschriebene Flimmern im Raum von
  `car` teilweise Kontaktschatten-Flimmern war. Der Eindruck spricht dafür.
- Dieselbe Frage stellt sich für jeden Screen-Space-Strahl, der gegen die
  Tiefe der Pixelmitte vergleicht (SSR, GTAO, Abtastung im GI) – nicht
  geprüft.

## Lehren

1. **Ein Effekt, der Fehler sichtbar macht, ist nicht ihre Ursache.** TAA
   wurde verdächtigt, weil das Flimmern nur mit TAA auftrat. Tatsächlich
   machte der Teilpixel-Versatz einen bestehenden Fehler sichtbar. Bei neuem
   Flimmern unter TAA zuerst fragen: Was ändert sich, wenn die Abtastung um
   einen halben Pixel wandert?
2. **Stehende Kamera zuerst.** Flimmert es schon im Stand, ist Bewegung nicht
   die Ursache – das schließt Reprojektion und Verlauf auf einen Schlag aus.
3. **Aufeinanderfolgende Bilder messen.** Einzelbilder im Abstand von
   Zehntelsekunden und Kamerasprünge per `camera_set` haben zweimal in die
   Irre geführt. Für Bewegung `screenshot` mit `frames` und `cameraStep`.
4. **Ein Maß, das im ruhigen Bild konstant ist.** Zeilenmittel bei
   Seitwärtsfahrt über eine Ebene ändern sich nur durch Fehler. Ein
   Schärfemaß dagegen misst Aliasing mit und ändert sich auch durch die
   Perspektive.
5. **Debug-Ansichten einzeln durchmessen, dann einzeln abschalten.** Der
   Schritt von „direktes Licht/Schatten flimmert“ zu „Kontaktschatten“ kam über
   Gegenproben ohne Wirkung (Bias, Filter, Auflösung) und eine mit Wirkung
   (Sonnenstand).
6. **Ein stehender Fehler ist auch ein Fehler.** Das dunkle Band gab es vorher
   schon; es fiel nur nicht auf, weil es still stand.
7. **Was doppelt gezeichnet wird, kämpft unter Jitter.** Alles, was in zwei
   Passes mit unterschiedlichen Matrizen gezeichnet und gegeneinander
   tiefengetestet wird, flackert, sobald TAA eine der Matrizen verschiebt.

Details und alle Zwischenschritte: `doc/PLAN_BILDQUALITAET_2.md` (Schritt 11).
