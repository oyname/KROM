# WebGallery auf Vulkan und DX11 prüfen

Die Aufnahme läuft in zwei versteckten Editor-Testprogrammen unter Windows.
Sie wählen die Spielkamera und lesen das Spielbild mit 960 × 540 Pixeln aus.
Dadurch kommen weder das Editor-Raster noch die Auswahlmarkierung ins Bild.
Die beiden Tests teilen sich mit dem Browser den Bewegungspfad aus
`projects/WebGallery/Assets/Scripts/GalleryPath.hpp`. Der Desktop-Test setzt
die Positionen aus diesem Header direkt. Er benötigt keine Projekt-DLL und
prüft auch keinen DLL-Reload. Meldungen über Platzhalter für GalleryMotion
sind bei diesen isolierten Projekten zu erwarten.

## Ablauf

Im konfigurierten Desktop-Build mit Vulkan, DX11 und Editor die Testziele
erstellen. Die Aufnahmen brauchen knapp 1 GB je Renderer und Maske. Den
Ausgabeordner für jeden neuen Durchlauf wechseln. Das Skript überschreibt
keine vorhandenen Messungen.

```powershell
$env:_CL_ = '/MP1'
$env:CMAKE_BUILD_PARALLEL_LEVEL = '2'
cmake --build out/desktop -j2 --target krom_editor_loading_tests krom_editor_loading_tests_dx11
python tests/capture_gallery.py out/gallery/base
python tests/capture_gallery.py out/gallery/sky --ibl --masks 1 3
python tests/gallery_stability.py out/gallery/sky/vulkan-011 out/gallery/sky/dx11-011
```

Die Auswertung benötigt NumPy. Für PNG-Folgen wird zusätzlich Pillow benötigt.
Für einen Kaltstart das Argument `--cache` weglassen. Mit `--cache out/gallery/base`
werden die Projekt-Shadercaches aus Maske 7 kopiert. Geräte- und Treibercaches
können über Läufe hinweg erhalten bleiben. Das Skript ändert ausschließlich
Kopien von WebGallery und schreibt die Editor-Voreinstellungen in ein
eigenes lokales Profil. Der Test verwendet dort den festen Präsentationsmodus
`Unlimited`, damit kein lastabhängiger Wechsel der Swapchain ein Bild auslässt.

| Bit | Im Test |
|---|---|
| 1 | Sonne mit drei Schattenkaskaden, Lambda 0,6, 2048 Texel je Kaskade |
| 2 | Lineare Screen-Space Reflections |
| 4 | Indirekte Beleuchtung mit Surface Cache und Radiance Cascades |

Die Maske ist die Summe der gesetzten Bits. Die Ordner zeigen sie binär.
AgX, EV 0, ein Sample, kein Post-AA, kein Bloom, kein GTAO und keine
Kontaktschatten gelten für alle Kombinationen. Ohne Umgebungsbild benutzt
die Szene konstantes Umgebungslicht. Für einen sichtbaren SSR-Vergleich
`--ibl` verwenden. Der Desktop-Shader `pbr_forward_plus.ps.hlsl` setzt
das Reflexionsgewicht nur im IBL-Pfad. Der Zusatzlauf lädt deshalb
`DemoProject/Assets/Textures/sky2.hdr` mit Stärke 1 und entfernter Sonne.

## Messwerte lesen

Nach fünf aufeinanderfolgenden Bildern mit opaken Draws und ohne laufende
Shader-Kompilierung folgen 30 Aufwärmbilder. Ein nachträglicher Shaderstart
bricht den Test ab. Die Prüfung erwartet pro Aufnahme sieben opake Draws,
die angeforderten Effekte und lückenlose Render-Bildnummern.

| Bilder | Bewegung |
|---|---|
| 0–119 | Kamera und Objekte ruhen |
| 120–239 | Kamera bewegt sich um 0,005 Einheiten je Bild nach rechts |
| 240–359 | Kamera ruht ohne Schnitt |
| 360–479 | Würfel bewegt sich um 0,0125 Einheiten je Bild nach rechts |

`960x540.rgba` enthält 480 unkomprimierte RGBA8-Bilder ohne Header.
`frames.csv` protokolliert die Transformationswerte und Renderstatistik,
`capture.json` die Revision und Laufdaten. Die Bildzeiten enthalten
GPU-Auslesen und Dateizugriffe und sind für FPS-Vergleiche ungeeignet.

`stability.csv` verfolgt dieselben Punkte auf der Rückwand und dem Boden
anhand der Kameraposition, Neigung und Brennweite. Die Spalten enthalten
den mittleren RGB-Wert sowie die mittlere und maximale absolute Änderung
zum vorigen Bild in 8-Bit-Kanalstufen. Der bewegte Würfel verdeckt zeitweise
die Bereiche am Pfosten und am Boden vor der Metallkugel. Dort ist ein
Helligkeitswechsel zu erwarten. Die Messwerte helfen bei der Auswahl der
zu kontrollierenden Bildfolgen. Für die visuelle Freigabe müssen insbesondere
Schattenkanten, Reflexionen und gleichmäßige Flächen in Bewegung geprüft werden.
