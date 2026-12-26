# Bildvergleich zur ersten WebGPU-Integration

Am 26.12.2026 auf einer GTX 1660 unter Windows, jeweils Release mit MSVC.
Verglichen wurden die Desktop-Editoren aus `f9f371c` und dem ersten
WebGPU-Build von `feat/webgpu` mit Browser-Vorschau und Export.
Die Aufnahmen prüfen die bisherigen Backends. Das reduzierte Webprofil
hat keine GI und lässt sich so nicht auf Bildgleichheit prüfen.

## Ablauf

1. Dieselbe Projektkopie von DemoProject in einem versteckten Editor öffnen,
   Szene „Room 2“ wählen. GI aktiv und angewandt, Stärke 1, Qualität hoch,
   Radiance Cascades aktiv, 0,25 m Raster, Gather-Historie 23.
2. Szene mit 1181 × 720 Pixeln aufnehmen. Kamera bei
   (2,96373 / 1,88205 / −15,4403), Pitch −14°, Yaw −543,622°, FOV 60°.
   Pro Folge acht Bilder im Editor-MCP-Raster mit vier Spalten und
   1600 Pixeln Zielbreite. Angeforderter Mindestabstand 16 ms.
3. Ruhende Kamera, Drehung um 0,15° pro Bild, Stillstand nach Rückkehr
   zur Startposition und separat bewegter „Cube“ mit −0,08 auf X je Bild.
   Für den letzten Test die Option für Szenenänderungen ausschließlich
   im isolierten Testprofil aktivieren. Keine Szenen speichern.

## Ergebnisse

Größter mittlerer absoluter Helligkeitsunterschied zweier aufeinanderfolgender
Bilder pro Folge in 8-Bit-Werten. Gewichtung R/G/B mit 0,2126 / 0,7152 /
0,0722, ohne Trennlinien des Rasters. Die Werte hängen auch von der Bewegung
und dem tatsächlich erreichten Aufnahmeabstand ab.

| Folge | Vulkan vorher | Vulkan danach | DX11 vorher | DX11 danach |
|---|---:|---:|---:|---:|
| Ruhe | 0,071 | 0,091 | 0,046 | 0,043 |
| Drehung | 3,259 | 3,270 | 1,951 | 1,949 |
| Nach Rückkehr | 0,161 | 0,153 | 0,045 | 0,050 |
| Bewegter Würfel | 1,585 | 1,522 | 1,027 | 1,008 |

Beim ersten DX11-Lauf des Ausgangsstands fehlten der sichtbare Würfel
und Bodenflächen hinter der Tür zeitweise, obwohl der Würfelschatten
sichtbar war. Die Projektladezeit lag bei rund 151 Sekunden. Bei erneutem
Start mit vorhandenem Shader-Cache waren die Flächen wieder da. Die
Ursache ist nicht isoliert. Die Tabelle verwendet die wiederholten DX11-Läufe
mit identischer Auflösung und gefülltem Cache.

## Kontrolllauf mit Shaderstatus und gleichmäßigen Flächen

Für den aussagekräftigeren zweiten Vergleich in der Testkopie
`Materials/Material_Boden.mat` durch `Materials/Weiss.mat` ersetzt. Vor der
ersten Aufnahme dreimal über je zwölf Frames und danach nochmals über 80
Frames mit `frame_stats` geprüft, dass `shadersCompiling` falsch ist.
Diese Abfrage berücksichtigt die offenen Varianten des ShaderRuntime und
die Schattenmaske. Bei weiteren Aufnahmen immer diesen Status abwarten.
Eine feste Wartezeit kann insbesondere bei DX11 zu kurz sein.
Für die Stillstandsfolge nach der Drehung den Endwinkel −542,572° gesetzt.

| Folge | Vulkan vorher | Vulkan danach | DX11 vorher | DX11 danach |
|---|---:|---:|---:|---:|
| Ruhe | 0,057 | 0,057 | 0,038 | 0,037 |
| Drehung | 1,678 | 0,961 | 0,957 | 0,966 |
| Am Endwinkel | 0,122 | 0,106 | 0,043 | 0,049 |
| Bewegter Würfel | 3,622 | 2,429 | 2,448 | 2,462 |

Der zuvor fehlende Würfel und die Bodenflächen waren bei abgeschlossener
Kompilierung vorhanden. Für den ersten DX11-Lauf liegt keine Statusprobe
vor. Daraus lässt sich kein dauerhafter Darstellungsfehler ableiten.
Die Bewegungsspitzen sind keine Qualitätsrangfolge. In der Vulkan-Referenz
zeigt das Raster ungleichmäßige Schritte des Würfels. In den kurzen Folgen
kein eindeutiger neuer Helligkeitssprung. Der Mittelwert allein schließt
lokales Flimmern nicht aus. Längere unterbrechungsfreie Kamerafahrten,
spiegelnde Materialien und ein erneuter DX11-Kaltstart mit protokolliertem
Shaderstatus bleiben offen. Keine Freigabe für Änderungen an GI oder
anderen Desktop-Effekten aus diesem Test ableiten.

Der erneute Test beider Editor-Builds mit WebBounce ergab bei erneut
bestätigtem Shaderstatus für Ruhe, Drehung, Endwinkel und Würfel dieselbe
Größenordnung. Unter Vulkan lagen die Maxima bei 0,058 / 1,664 / 0,110 /
3,631, unter DX11 bei 0,021 / 0,962 / 0,057 / 2,425. Die Referenz und die
Auflösung blieben gleich. Die Bewegungsspitzen schwanken zwischen Läufen.
