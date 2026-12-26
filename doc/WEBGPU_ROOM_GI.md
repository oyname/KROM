# WebGPU-GI in Room 2

## Messaufbau

Chrome mit NVIDIA Turing (GTX 1660), 960 × 540 Pixel, Projektkopie von Room 2 mit demselben GalleryPath wie bei den Desktop-Aufnahmen. Profil 15 aktiviert kaskadierte Schatten, SSR und GI mit zwei Strahlintervallen. EV 0,5 ist fest. Die Kamera blickt auf große Wand-, Boden- und Deckenflächen. Der Webexport meldet den fehlenden Partikelemitter.

Die ersten 120 Bilder sind in Ruhe, danach fährt die Kamera 120 Bilder seitlich, steht 120 Bilder still und der Würfel bewegt sich in den letzten 120 Bildern. Die Bildprüfung liest jedes Bild einzeln zurück. Der zweite Durchlauf misst denselben Pfad nach 30 Aufwärmbildern ohne Readback oder Schreibzugriffe für die Bilddateien. Die Zeit bezieht sich auf aufeinanderfolgende Einreichungen beim Browser. Die Bildnummer und die Kamera werden in beiden Läufen kontrolliert. GPU-Zeitstempel stammen aus einem separaten Diagnoselauf. Die Zeiten sind keine Messung der Monitor-Bildrate.

### Reproduktion

Vorausgesetzt sind die [Desktop-Referenzen](WEBGPU_GALLERY_BROWSER.md), die dort vorbereitete Projektkopie, die Web-Toolchain, Chrome mit Playwright und Python mit NumPy. Die Zielverzeichnisse für neue Läufe sollten leer sein.

```powershell
$env:_CL_='/MP1'
$env:EMCC_CORES='2'
$env:BINARYEN_CORES='2'
$env:CMAKE_BUILD_PARALLEL_LEVEL='2'
python tests/webgpu_gallery_cases.py room out/GalleryRoomPerf --source out/gallery/room-source
python tools/web_export.py out/GalleryRoomPerf --quality --effects 15
$env:GALLERY_CAMERA_X='2.96372509'
$env:GALLERY_CUBE_X='6.39'
$env:GALLERY_RAYS='1'
$env:GALLERY_PERF='1'
node tests/webgpu_gallery.cjs out/GalleryRoomPerf/Build/Web out/gallery/gi-run 15 480
python tests/webgpu_room_perf.py out/gallery/gi-run/1111 --room out/gallery/room-source --references out/gallery/room-vulkan out/gallery/room-dx11
Remove-Item Env:GALLERY_PERF
$env:GALLERY_GPU_TIMING='1'
node tests/webgpu_gallery.cjs out/GalleryRoomPerf/Build/Web out/gallery/gi-time 15 2
Remove-Item Env:GALLERY_GPU_TIMING
```

`motion.csv` erfasst die Dauer und zählt neu angelegte Buffer, deren Kapazität, die per `writeBuffer` übertragenen Bytes, Bind Groups und Compute-Pässe. Die GPU-Abfrage legt `passes.json` an. `room-perf.json` enthält die vier Phasen, die Oberflächenmessungen und für alle 480 Bilder die absolute Differenz der RGB-Kanäle zu jeder Referenz. 255 entspricht dem gesamten Wertebereich eines Kanals. `stability.csv` verfolgt dieselben Weltpositionen während der Kamerafahrt.

## Ergebnis am 26. Dezember 2026

Die Ausgangsmessung liegt unter `out/gallery/gi-base/1111`, die neue Aufnahme unter `out/gallery/gi-smooth/1111`. Referenzen sind die ursprünglichen Vulkan- und DX11-Reihen unter `out/gallery/room-vulkan` und `out/gallery/room-dx11`. Die lokalen Messdaten sind nicht im Repository enthalten.

| Phase | Median vorher → nachher in ms | p95 vorher → nachher in ms | Größter mittlerer Schritt Wand / Boden / Decke nachher |
|---|---:|---:|---:|
| Ruhe | 80,70 → 34,70 | 83,90 → 43,09 | 0 / 0 / 0 |
| Kamerafahrt | 80,75 → 34,70 | 89,44 → 48,74 | 0,058 / 0,043 / 0,129 |
| Stopp | 80,90 → 34,60 | 83,70 → 41,71 | 0 / 0 / 0 |
| Objektbewegung | 80,95 → 34,70 | 84,40 → 41,63 | 0,088 / 0,089 / 0,076 |

Über alle 480 Einreichungen sank der Median von 80,9 auf 34,7 ms, das 95. Perzentil von 84,51 auf 42,62 ms und das 99. Perzentil von 91,71 auf 68,51 ms. Der Mittelwert liegt bei 34,03 ms. Damit ist eine stabile Ausgabe von 60 Bildern pro Sekunde auf dieser Karte weiterhin außer Reichweite. Browser, Treiber und Hintergrundlast beeinflussen die Einzelzeiten.

| RGB-Mittel, Bild 119 | Wand | Boden | Decke |
|---|---:|---:|---:|
| Vulkan | 71,76 | 80,82 | 78,43 |
| DX11 | 74,03 | 82,68 | 80,39 |
| Web vorher | 69,68 | 78,45 | 69,05 |
| Web nachher | 72,75 | 81,69 | 75,47 |

Die mittlere absolute Abweichung aller RGB-Kanäle aller 480 Vollbilder einschließlich der Aufhellphase der Desktop-GI fiel gegen Vulkan von 13,269 auf 3,177 und gegen DX11 von 14,095 auf 3,891. Gegen Vulkan betrug sie in den vier Phasen 3,572 / 3,218 / 3,143 / 2,774, gegen DX11 4,085 / 4,013 / 3,893 / 3,572. Wiederholte Desktop-Starts schwankten an den Messstellen ungefähr zwischen 72 und 81, 81 und 89 sowie 78 und 86. Die Decke bleibt im Browser etwa drei Stufen unter der ersten Vulkan-Referenz. Auch die Schattenkontur am Würfel und die indirekte Helligkeit unter der hinteren Rampe unterscheiden sich noch. Eine identische Ausgabe ist damit nicht belegt.

### Stabilität

Zusätzlich zu den flächenweiten Werten untersucht `tests/gallery_room_tiles.py` 16 × 16 Pixel große Felder der ruhenden Wand und des Bodens während der Würfelbewegung. Die Zwischenversion `gi-strata` verwarf die Vorgeschichte bei einer festen Helligkeitsschwelle. Dadurch sprang in Bild 410 die Wand bei (608, 256) von 60,62 auf 63,87. Mit kontinuierlicher Gewichtung auf bestätigten Empfängerflächen sind die Werte 60,62 → 60,93 → 61,21. Der größte Schritt über alle Wandfelder beträgt jetzt 0,496, p99 liegt bei 0,167. Der Boden erreicht 0,820, p99 liegt bei 0,331. Das Bodenmaximum bei (320, 416) in Bild 399 folgt einem kontinuierlichen Anstieg von 86,02 über 86,70 und 87,52 auf 88,18. Vorher lagen die Spitzen bei 0,663 und 0,647. Der höhere Bodenwert hängt mit der stärkeren Lichtänderung beim Vorbeiziehen des Würfels zusammen. Die mittlere Änderung der Wand im Bild 376 liegt bei 0,043, die des Bodens im Bild 407 bei 0,082.

Die vollständigen Projektdateien für den zweiten Test der Rampenschatten stammen aus derselben Kopie. Nur `settings.rendering.giFarShadows` wurde für einen separaten Export auf `false` gesetzt. Mit `--without-far out/gallery/gi-explicit-off/1111` prüft die Auswertung den zweiten Export gegen Bild 0. Die Rampe bei (710, 210) ergibt mit Fernschatten 10,7 statt 54,7, das Vergleichsfenster der nahen Wand bleibt pixelgleich. Der Desktop erreicht bei Bild 119 an der Rampe etwa 21. Diese Restabweichung bleibt sichtbar.

## Technischer Stand und Kosten

* Animierte Geometrie behält ihre Vertex- und Indexpuffer sowie die Topologie des lokalen Beschleunigungsbaums. Bei einer geänderten Knochenpalette werden Dreiecke und Knoten von den Blättern zur Wurzel nachgeführt. Das gilt auch bei unveränderter äußerer Box. Die Beleuchtung wird bei solchen Änderungen neu berechnet. Unveränderte Zeichendaten behalten ihre Bind Groups.
* Für Sonnen-, Umgebungs- und Emissionslicht werden die gleichen Treffer während sechs Lichtübertragungen wiederverwendet. Kleine Meshes verteilen die Integration auf 64 parallele Lanes. Die CPU liefert pro Dreieck 1 bis 64 Strahlen. Auch oberhalb von 4.096 Dreiecken bleibt mindestens ein Strahl je Dreieck erhalten. Das kostet auf hochaufgelösten Modellen zusätzliche Zeit. Die konservative Schätzung des GI-Speicherbedarfs ist auf 64 MiB begrenzt. Bei Überschreitung bleibt die Umgebungsbeleuchtung aktiv.
* Punkt- und Spotlichter teilen sich 128 deterministische Pfade. Die ersten drei Reflexionen werden vollständig ausgewertet. Für die folgenden neun werden je drei aufeinanderfolgende Treffer zu einer Gruppe zusammengefasst. Ein fest gewählter Treffer pro Gruppe erhält das dreifache Gewicht. Das hält die Zahl der potenziellen Lichtbeiträge auf maximal 768 je Sonde. Im Diagnoselauf kostete die vollständige Auswertung aller zwölf Reflexionen 46,1 ms GPU-Zeit pro Bild, die Stichprobe etwa 32,9 ms. Bei mehreren Lichtern sinkt die Zahl der Pfade je Licht.
* Sichtprüfungen der indirekten Sonnenbeleuchtung erfolgen im Weltraum. Das verhindert fälschlich helle Treffer außerhalb des Kameraausschnitts. Bei aktiver GI und Fernschatten blendet die letzte Schattenkaskade in die per Strahl geprüfte Sonnenbeleuchtung über. Bei deaktivierten Fernschatten bleibt die weiche Ausblendung der Schattenkarte bestehen. Die Materialtexturen nutzen Mipmaps und vierfache anisotrope Filterung.
* Die 480 Messbilder benötigen im Mittel 6,10 statt 8,55 MB Buffer-Uploads je Bild. Die Zahl neuer GPU-Buffer sinkt im Mittel von 5,95 auf 0, die Zahl der Bind Groups von 59 auf 13. Die Zahl der Compute-Pässe steigt von 5 auf 9. Der größte Teil der Übertragung entfällt weiterhin auf die animierten Meshes und ihre Beschleunigungsdaten. Die GPU-Zeit bleibt bei vielen Lichtpfaden und den gefilterten lokalen Schatten relevant. Die stationäre Wiederverwendung ist an tatsächlich unveränderte Kamera-, Licht-, Geometrie- und Materialdaten gebunden.

Die Tests betreffen die vorbereitete Room-2-Kopie in Chrome. Die GI bleibt experimentell. Für andere Räume, mehrere bewegte Lichtquellen und Mobilgeräte fehlt ein gleichwertiger Vorher-Nachher-Vergleich.

## Weitere Prüfungen

In der isolierten WebProbes-Kopie wurden alle 21 Fälle in Chrome gerendert und mit `python tests/webgpu_probes.py measure out/gallery/gi-motion` ausgewertet. Beide Trennwandtests blieben bei geschlossener Wand vollständig schwarz. Nach Entfernung lagen die RGB-Mittel bei 45,04 und 44,86. Die Rückkehr zur Ausgangsszene ergab keine geänderten Kanäle. Die Schattenkaskaden durchliefen im Stand und mit bewegtem Schattenwerfer jeweils die Folge 1, 2, 3, 4 und den Außenbereich. Die Bilder auf dem Rückweg stimmten mit dem Hinweg überein. Zwei zusätzliche Bodenmodelle mit 4.096 und 4.097 Dreiecken ergaben denselben indirekten Helligkeitsverlauf. Beim verformten Quader mit unveränderten Außenmaßen änderte sich die indirekte Beleuchtung wie erwartet. HDR, UI, lokales Licht, SSR-Verdeckung und die animierte Schattensilhouette sind ebenfalls Teil dieser Prüfung.

Die 480er-Reihe verwendet aktivierte Fernschatten. Anschließend wurde für den deaktivierten Zweig die weiche Ausblendung wiederhergestellt und alle vier Kaskadenreihen mit jeweils 241 Bildern wiederholt. Protokolle stehen lokal unter `out/gi-regress-final.log`, `out/gi-regress-io.log` und `out/gi-regress-fade.log`. Nach einem Timeout bei der Übertragung eines 16-MB-Bildblocks wurde für den Upload eine eigene Frist eingeräumt. Die Reihenfolge und die Vollständigkeit jeder Aufnahme bleiben geprüft.

Der erneute Room-2-Export mit dem finalen Shader liegt in `out/GalleryRoomPerf/Build/Web`. Im abschließenden Kurztest mit GPU-Zeitstempeln wichen gegenüber den ersten beiden Bildern von `gi-smooth` insgesamt 437 von 4.147.200 RGBA-Kanälen um jeweils eine Stufe ab. Die drei Messflächen blieben gleich. Der Median der summierten GPU-Pässe betrug 32,64 ms über 41 Stichproben. Davon entfielen etwa 13,0 ms auf den Sondendurchlauf, 9,5 ms auf die Aktualisierung der Dreiecksbeleuchtung und 6,7 ms auf die HDR-Beleuchtung. Der DXC- und Tint-Test `tests/test_web_shaders.py` lief ohne Fehler.
