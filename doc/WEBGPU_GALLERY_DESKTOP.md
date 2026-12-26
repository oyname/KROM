# WebGallery auf Vulkan und DX11 prüfen

Die Aufnahme läuft in zwei versteckten Editor-Testprogrammen unter Windows.
Sie wählen die Spielkamera und lesen das Spielbild mit 960 × 540 Pixeln aus.
Dadurch kommen weder das Editor-Raster noch die Auswahlmarkierung ins Bild.
Die beiden Tests teilen sich mit dem Browser den Bewegungspfad aus
`projects/WebGallery/Assets/Scripts/GalleryPath.hpp`. Der Desktop-Test setzt
die Positionen aus diesem Header direkt. Er benötigt keine Projekt-DLL und
prüft auch keinen DLL-Reload. Meldungen über Platzhalter für GalleryMotion
sind bei diesen isolierten Projekten zu erwarten.

## Dunkle Punkte auf der matten Kugel

`python -B tests/gallery_sphere.py out/sphere-check` erstellt zwei isolierte
Projektkopien und prüft je 480 Bilder auf Vulkan und DX11. Der Zielordner
braucht etwa 2 GB freien Speicher. Die Testprogramme müssen bereits gebaut sein.
`--check-only` liest einen einzelnen Aufnahmeordner mit Rohdaten oder ZIP.

Die Kamera steht bei (−5,02961, 3,19573, 10,7802), mit −10° Neigung, −21,45°
Gierwinkel und 60° vertikalem Sichtfeld. Die Punkte waren bei ausgeschalteter
GI im Debugbild der Sonnenverschattung sichtbar. Das Abschalten der
Kontaktschatten änderte sie nicht. Bei nahezu senkrechtem Lichteinfall gingen
der neigungsabhängige Tiefenversatz und der Normalenversatz gleichzeitig
gegen null. Die Forward+-Schattenmaske behält dort für die Sonne einen
Anteil des eingestellten Normalenversatzes bei. Ein Wert von null bleibt null.

Im mitbewegten Ausschnitt von 21 × 11 Pixeln auf der beleuchteten Kugel
stieg das Minimum im Grünkanal auf beiden APIs von 45 auf 165. Der größte
Schritt zwischen zwei Bildern fiel von 41 auf 2. Die Schwellwerte gelten
für die unveränderte WebGallery mit dieser Kamera und Belichtung.

Für Room 2 mit aktiver GI wurden zusätzlich je 480 Bilder pro Durchgang mit
kaltem und vorgewärmtem Shader-Cache verglichen. Die Raumhelligkeit ist
zwischen Starts nicht reproduzierbar. Am Ende der ersten 120 Bilder lagen
die Mittelwerte der Wand je nach Lauf und API bei 72–81, am Boden bei
81–89 und an der Decke bei 78–86. Die neueren Durchgänge waren heller.
Auch mit unverändertem Shader gab es Unterschiede. Die Ursache dieser
Streuung ist offen. Bei einer DX11-Kamerafahrt änderte sich der Mittelwert
des Deckenausschnitts innerhalb eines Bildes um bis zu 1,29 Stufen.
Der Kugeltest bewertet diese GI-Schwankungen nicht.

## Lokale Sprünge in Room 2

`python -B tests/gallery_room_tiles.py out/gallery/room-vulkan out/gallery/room-dx11 out/gallery/gi-smooth/1111`
prüft zusätzlich die Bewegung des Würfels von Bild 359 bis 479. Die Kamera
steht in dieser Phase still. Das Skript zerlegt zwei große Ausschnitte von
Wand und Boden in 16 × 16 Pixel und meldet das 99. Perzentil sowie das
Maximum der absoluten Änderung des mittleren RGB-Werts je Kachel und Bild.
Die Koordinaten setzen den Testpfad aus Room 2 und 960 × 540 Pixel voraus.
Mit `--limit 2` lässt sich ein sprunghafter Wechsel wie der an der Wand in
Bild 410 der Zwischenfassung als Fehler melden.

| Aufnahme | Maximum Wand | Maximum Boden |
|---|---:|---:|
| Vulkan-Referenz | 0,378 | 0,831 |
| DX11-Referenz | 0,237 | 1,089 |
| WebGPU vor der GI-Änderung | 0,663 | 0,647 |
| WebGPU mit abrupter Ablehnung der Vorgeschichte | 3,251 | 1,518 |
| WebGPU mit kontinuierlichem Übergang | 0,496 | 0,820 |

Der Test schließt den Würfel, seinen direkten Schatten und die Tür aus.
Er ergänzt die Prüfung von Kamerafahrt und Stillstand in `gallery_stability.py`.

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
Die Auswertung kann diese Datei auch direkt aus `960x540.rgba.zip` lesen.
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

## Erste Messung vom 26. Dezember 2026

Windows, GTX 1660, Release, WebGallery mit Bounds wie in `e45f831`, Desktop-
Aufnahmecode aus `8fe4e32`. Die 16 Folgen ohne Umgebungsbild enthielten jeweils
480 fortlaufende Render-IDs, sieben opake Draws und je nach Maske null oder
drei Schattenansichten. Die Daten lagen unter `out/gallery/gallery2`. Diese
ersten Folgen benutzten noch die automatische VSync-Einstellung. Bei den
späteren IBL-Versuchen mit SSR waren in zwei Vulkan-Läufen Bilder doppelt.
Der Wechsel der Swapchain unter Last fiel mit einer Wiederholung und dem
darauffolgenden doppelten Bewegungsschritt zusammen. Beide Folgen wurden
verworfen. Die vier IBL-Aufnahmen unter `out/gallery/sky` bestanden mit
festem Präsentationsmodus und fortlaufenden IDs.

Die folgende Tabelle zeigt für jede Phase die größte mittlere absolute
Änderung zwischen benachbarten Bildern. Pro Zelle stehen die Werte für
Rückwand und Boden in 8-Bit-Kanalstufen. Das sind Messwerte der Testflächen,
keine Aussage über die gesamte Szene oder die Framezeit.

| Backend und Maske | Ruhe | Fahrt | Stopp | Würfel |
|---|---:|---:|---:|---:|
| Vulkan 001 | 0 / 0 | 0,001 / 0 | 0 / 0 | 0 / 0 |
| DX11 001 | 0 / 0 | 0,001 / 0 | 0 / 0 | 0 / 0 |
| Vulkan 111 | 0,019 / 0,018 | 0,007 / 0,022 | 0,010 / 0,011 | 0,020 / 0,050 |
| DX11 111 | 0,147 / 0,052 | 0,004 / 0,011 | 0,006 / 0,011 | 0,027 / 0,122 |
| Vulkan 011 mit IBL | 0 / 0 | 0,001 / 0,153 | 0 / 0 | 0 / 0,199 |
| DX11 011 mit IBL | 0 / 0 | 0,001 / 0,152 | 0 / 0 | 0 / 0,199 |

Bei DX11 mit Maske 100 änderte sich der Boden zwischen Bild 0 und 1 noch um
0,413 Stufen im Mittel. Die GI konvergierte damit nach dem Shader-Warm-up
weiter. Im letzten Schritt der Ruhephase betrug die Änderung 0,00022 Stufen.
Die Aufnahmen zeigen bei IBL in Bild 0 einen sichtbaren SSR-Beitrag auf
beiden Backends. Mit und ohne SSR unterschieden sich jeweils über 163.000
Pixel um mehr als eine Kanalstufe. Ohne IBL blieben die Vergleichsbilder
0, 239 und 479 bei 000 gegen 010 auf beiden Backends gleich.

## Zusatzvergleich in Room 2

Die Aufnahme vom selben Tag verwendete die DemoProject-Kopie der
[früheren Regression](WEBGPU_REGRESSION.md) aus `out/reference/src/projects`.
Mit der Projektversion im aktuellen Checkout lässt sich die Prüfung so wiederholen.

```powershell
python tests/prepare_room_gallery.py projects/DemoProject out/room-source
python tests/capture_gallery.py out/room-results --room out/room-source
python tests/gallery_stability.py --room out/room-source out/room-results/room-vulkan out/room-results/room-dx11
```

Die isolierte Kopie verwendet die ursprüngliche Editor-Kameraposition mit
60° vertikalem Sichtfeld, Belichtung fest bei EV 0,5 und dieselben
Lichtquellen. Zwei Elternobjekte versetzen die lokalen Bewegungen des
GalleryPath an die Positionen von Kamera und Würfel. Projektskripte bleiben
aus. Die Aufnahme verwendet ein Sample, SSR, GI und Radiance Cascades.
GTAO, Bloom, Post-AA und Kontaktschatten bleiben aus. Deshalb ist dies
kein direkter Bildvergleich mit dem früheren Editor-Vorschauraster.

Mit leerem Projekt-Shadercache betrug die Zeit vom Beginn der Shaderprüfung
bis zum ersten aufgenommenen Bild inklusive Aufwärmen 43,1 s unter Vulkan
und 170,3 s unter DX11. Beide Folgen enthielten je 480 fortlaufende
Render-IDs. Bei DX11 waren Würfel und Boden bereits in Bild 0 sichtbar.
Die mittlere Kanalhelligkeit auf der untersuchten Wandfläche stieg bei
Vulkan von 60,28 in Bild 0 auf 71,76 in Bild 119. Die größte mittlere
Änderung auf dem Boden betrug in der ersten Ruhephase 1,631 Stufen auf
Vulkan und 0,052 auf DX11. Nach dem Anhalten waren es 0,079 und 0,021.
Der Shaderstatus alleine garantiert also keine vollständig eingependelte
indirekte Beleuchtung. Eine vollständige visuelle Abnahme steht aus.

## Synchroner Bildvergleich

`tests/gallery_review.py` liest eine Desktop- und eine Browserfolge, prüft
ihre Bildnummern und Bewegungsdaten und bettet die Aufnahmen verlustfrei
in eine lokale HTML-Datei ein. Pillow wird nur beim Erstellen benötigt.
Der Browser braucht danach keinen Server. Der Vergleich spielt immer die
beiden Bilder derselben Nummer ab. Er wartet auf das Laden beider Bilder,
auch wenn die Wiedergabe dadurch langsamer wird.

```powershell
python tests/gallery_review.py out/gallery/base/vulkan-001 out/gallery/browser/001 out/gallery/WebGallery.html
python tests/gallery_review.py out/room-results/room-vulkan out/gallery/room-filter/1111 out/gallery/Room2-Filter.html --title "Room 2 · Indirekte Beleuchtung (experimentell)"
```

In der Differenzansicht erscheint jeder absolute Kanalabstand vierfach
verstärkt. Mit der Leertaste pausieren und mit den Pfeiltasten jeweils
ein Bild weiterschalten. Die ersten Bilder nach der Shaderkompilierung
und nach dem Anhalten der Kamera separat ansehen.
