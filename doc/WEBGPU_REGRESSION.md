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

In den kurzen Vergleichsfolgen kein eindeutiger neuer Helligkeitssprung.
Die Kennzahl allein schließt lokales Flimmern nicht aus. Offene Prüfungen
umfassen längere Fahrten mit Halt ohne Rücksprung, einen durchgehend
gleichmäßigen Boden statt des strukturierten Bodens in „Room 2“,
spiegelnde Materialien und den DX11-Kaltstart. Keine Freigabe für
Änderungen an GI oder anderen Desktop-Effekten aus diesem Test ableiten.
