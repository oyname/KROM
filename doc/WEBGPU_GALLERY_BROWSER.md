# WebGallery in Chrome

Für den aktuellen Stand der indirekten Beleuchtung und der Laufzeit in Room 2 siehe [GI-Messung mit Bewegungsfolge](WEBGPU_ROOM_GI.md). Die folgenden älteren Messreihen bleiben als Vergleich erhalten.

## Testen im Editor

Projekt [WebGallery](../projects/WebGallery/krom-project.json) öffnen.
Unter **Projekt → Szenen und Build → Web (WebGPU Beta) → WebGPU-Profil** die Option **3D-Qualität (Beta)** wählen.
**Übernehmen** speichert die Auswahl für dieses Projekt. Sie wird beim nächsten
Export oder bei der Vorschau in die Startseite eingebettet. Eine Änderung
am Windows-Renderer ist dafür nicht nötig. Das Basisprofil bleibt die
Voreinstellung. Das Beispiel bewegt Kamera und Würfel automatisch.

Im Qualitätsprofil lassen sich Sonnenschatten, Reflexionen und indirekte
Beleuchtung einzeln schalten. Radiance Cascades lassen sich mit aktiver
GI ausprobieren. Beide GI-Verfahren sind experimentell. Für die stabilste
Vergleichsbasis zunächst nur Sonnenschatten einschalten. **Szene im Browser
testen** startet den lokalen Server. **Web exportieren** schreibt das Spiel
in `Build/Web`. Der Browser braucht einen sicheren Ursprung wie HTTPS oder
localhost. Die Datei `manifest.json` enthält Profil, Effektmaske,
Szenen mit vorberechneter Umgebung und Shader-Prüfsummen.

## Export aus der Konsole

Voraussetzungen und Werkzeugpfade stehen in [WEBGPU.md](WEBGPU.md). Alle
Builds einzeln ausführen. Der Export begrenzt CMake auf zwei parallele
Aufgaben und setzt auch die Limits für Emscripten und Binaryen.

```powershell
$env:_CL_ = '/MP1'
$env:CMAKE_BUILD_PARALLEL_LEVEL = '2'
$env:EMCC_CORES = '2'
$env:BINARYEN_CORES = '2'
python tools/web_export.py projects/WebGallery --quality --effects 3
python -m http.server 8080 --bind 127.0.0.1 --directory projects/WebGallery/Build/Web
```

Die Effektmaske ist die Summe der eingeschalteten Optionen.

| Wert | Wirkung |
|---:|---|
| 1 | Gerichtete Schatten. Die Sonne braucht aktivierte Schatten. |
| 2 | Lineare SSR mit horizontalem und vertikalem Filter. |
| 4 | Diffuse GI über die KROM-Szenen-BVH und Bildschirmproben. |
| 8 | Zweites Entfernungsintervall mit gröberem Probenraster. Erfordert 4. |

Zum Vergleichen lassen sich die Einstellungen ohne erneuten Export
überschreiben. `?quality=0` wählt das Basisprofil. `?quality=1&effects=1`
zeigt nur die Schatten. Mit `?quality=1&effects=7&cascades=1` sind
alle drei Effekte und das zweite Entfernungsintervall aktiv. In der
Chrome-Konsole die Meldungen zu aktivem Profil und fehlenden Ressourcen
beachten.

## Datenfluss

Der Export berechnet die Umgebung mit dem CPU-Code aus `IBLBaker` und
`TextureImporter`. Das Hilfsprogramm `krom_web_ibl.js` läuft beim Export
unter Node aus dem emsdk. Textur, Intensität, Sonnenentfernung und Drehung
stammen aus der gespeicherten Szene. Der lokale Cache liegt in `out/web/ibl`.
Nur die exportierte Szenenkopie erhält den Pfad zur vorberechneten Umgebung.
Im Browser werden die Würfeltexturen und die vorgefilterten Rauheitsstufen
hochgeladen. Die BRDF-Tabelle wird einmal mit 256 × 256 Texeln und je
256 Stichproben auf der GPU integriert.

Die statischen Netze bleiben als lokale Geometrie in GPU-Puffern.
Für einfache Materialgraphen wertet der Qualitätsmodus direkt angeschlossene
Farb-, Wert- und Texturknoten sowie UV-Skalierung und Verschiebung aus.
Die Box-Projektion verwendet die Desktop-Funktion `KromPbrUV`. Grundfarbe
und Normalmap teilen sich die UV-Transformation. Komplexe Graphoperationen,
getrennte UV-Kanäle und zeitabhängige Ausdrücke sind noch offen.
Bei vorhandener Knochenpalette verwenden Schatten und Materialpass dieselben
verformten Positionen. Alpha-Ausschnitte verwenden in beiden Pässen dieselbe
Textur und Schwelle. Der Sonnenatlas verwendet bis zu vier Kaskaden mit
`ShadowViewBuilder::BuildDirectional`, eingerasteter Projektion und gefilterten
Tiefenvergleichen. Das G-Buffer-Verfahren schreibt Basisfarbe und Metallanteil,
Normale und Rauheit, Emission und Verdeckung sowie Materialparameter.
Die Beleuchtung liefert lineare HDR-Farbe, Reflexionsgewicht und bereits
vorhandenes Umgebungslicht. Der SSR-Pass ersetzt dessen Anteil entsprechend
der Treffergüte. AgX und die sRGB-Ausgabe laufen vor Sprites und UI.

Der GI-Pfad verwendet `MeshBvh` und `SceneBvh` mit einem begrenzten
Speicherbudget. Die Proben verfolgen 64 feste Richtungen pro 8 × 8 Pixel.
Das alternative Verfahren trennt die Intervalle bei 1,5 Welteinheiten.
Es verwendet für das entfernte Intervall 16 × 16 Pixel und prüft beim
Zusammenführen Tiefe und Normale. Für die Historie stehen zwei getrennte
Texturpaare zur Verfügung. Beim Wechsel der Szene und bei Größenänderungen
verfallen die früheren Daten.

Der Cache speichert die Beleuchtung pro instanziertem Dreieck. Drei
aufeinanderfolgende Berechnungen verwenden getrennte Eingabe- und
Ausgabepuffer. Der diffuse und breit spiegelnde Reflexionsgrad folgt
`MaterialReflectance` in `surface_cache_update.hlsl`. Bei Änderungen werden
die Puffer neu aufgebaut, um zurückbleibende Lichtabdrücke zu vermeiden. Die
Sonnenabschattung wird am Treffpunkt ausgewertet. Für nahe Punkt- und
Spotquellen mittelt der Cache den diffusen Beitrag über die Fläche des
Dreiecks. Bis zu acht lokale Quellen gehen in die direkte Beleuchtung ein.
Für ihre Sichtbarkeit werden Strahlen durch den Szenen-BVH verfolgt.
Direkte Beleuchtung, Sonnenatlas und indirekte Reflexionen nutzen verschiedene
Pässe. Das BVH-Budget beträgt 64 MiB. Bei Überschreitung bleiben die
Umgebungsbeleuchtung und direkte Beleuchtung verfügbar. Der Renderer
meldet die Umschaltung auf der Konsole.

Die drei Rechenschritte haben pro Instanz ein festes Strahlenbudget von
je 4096 für das Flächenlicht, höchstens 64 pro Dreieck. Bei mehr als
4096 Dreiecken pro Instanz bleibt im Cache nur der direkte Sonnenanteil.
Die sekundären Strahlen verwenden angenäherte Materialfarben. Transparenz,
Alpha-Ausschnitte und feine Texturmuster werden dabei nicht vollständig
aufgelöst. Die Schattenkarte der Sonne und der sichtbare Materialpass
verwenden dagegen die tatsächliche Alpha-Textur.

## Diagnose

`&debug=N` an die Adresse mit aktivem Qualitätsprofil anhängen.

| N | Darstellung |
|---:|---|
| 1 | Welt-Normale |
| 2 | Sichtbarkeit der Sonne |
| 3 | Kaskadenindex und Übergang |
| 4 | Schattenatlas |
| 5 | Abstand entlang der Kamerarichtung, durch 30 geteilt |
| 6 | SSR-Treffergewicht |
| 7 | Gefilterte Trefferfarbe |
| 8 | Indirekter diffuser Anteil |
| 9 | Alter der GI-Historie |
| 10 | Von Objektbewegung betroffene Bereiche |

Die WebGallery lädt ab Werk keine Umgebungskarte. Ohne IBL ist das
Reflexionsgewicht wie im Desktop-Shader null. Die SSR-Bildprüfung verwendet
deshalb zusätzlich eine Projektkopie mit `sky2.hdr`, bereinigter Sonne und
Intensität 1. Die Kamera bestimmt die Darstellung des Himmels.
Mit `&contact=1` lassen sich zusätzliche Kontaktschatten testen.
Mit `&checkRays=1` und aktiver GI vergleicht der Renderer acht definierte
Strahlen gegen die CPU. Er prüft Distanz, Material und Normale.

## Bildfolgen und Vergleich

Für den Test sind Node, Playwright, Chrome und für die Auswertung NumPy
erforderlich. Etwa 1 GB freien Platz pro Maske einplanen. Frische
Ausgabeverzeichnisse verwenden. Die Vergleichsaufnahmen auf Windows sind in
[WEBGPU_GALLERY_DESKTOP.md](WEBGPU_GALLERY_DESKTOP.md) beschrieben.

```powershell
python tests/test_web_shaders.py
$env:GALLERY_RAYS = "1"
node tests/webgpu_gallery.cjs projects/WebGallery/Build/Web out/gallery/browser 0,1,2,3,4,5,6,7,15 480
python tests/gallery_stability.py out/gallery/browser/001 out/gallery/browser/111 out/gallery/browser/1111
```

Die Bildfolge enthält 120 Bilder mit ruhender Kamera, 120 mit langsamer
Fahrt, 120 direkt nach dem Anhalten und 120 mit bewegtem Würfel.
Der Test hält nach jedem angeforderten Bild die weitere Bildausgabe an und
prüft die fortlaufenden Einreichungsnummern und die Kameraposition.
`960x540.rgba` enthält die vollständige Folge in RGBA8 ohne Kopfzeile.
`frames.csv` protokolliert Messzeit, Bildnummer und Positionen.
`sample.png` zeigt das letzte Bild. Die Hochformataufnahme prüft den
Größenwechsel. `run.json` enthält die vor der Aufnahme gemessenen Abstände
zwischen Einreichungen, den Adapter und JS-Speicher. Diese Werte messen
weder die GPU-Ausführungsdauer noch den gesamten Speicherverbrauch.

Für eine Szene mit versetzten Elternobjekten geben `GALLERY_CAMERA_X`
und `GALLERY_CUBE_X` die X-Verschiebungen in Weltkoordinaten an. Der
Kamerawert wird bei jeder Einreichung aus der Szene ausgelesen. Die
Würfelspalte enthält die Sollposition aus dem gemeinsamen Bewegungspfad.
Für „Room 2“ berechnet `--room` die Projektion der separaten Messflächen.
Die Testkopie übernimmt die Desktop-Vorlage und ergänzt ausschließlich den
gemeinsamen Bewegungspfad. Das ursprüngliche Spielskript bleibt außen vor.

```powershell
python tests/prepare_room_gallery.py projects/DemoProject out/gallery/room-source
python tests/webgpu_gallery_cases.py room out/GalleryRoomQA --source out/gallery/room-source
python tools/web_export.py out/GalleryRoomQA --quality --effects 15
$env:GALLERY_CAMERA_X = "2.96372509"
$env:GALLERY_CUBE_X = "6.39"
node tests/webgpu_gallery.cjs out/GalleryRoomQA/Build/Web out/gallery/room-web 15 480
python tests/gallery_stability.py --room out/gallery/room-source out/gallery/room-web/1111
Remove-Item Env:GALLERY_CAMERA_X, Env:GALLERY_CUBE_X
```

Die Sonderfälle prüfen unsichtbare Werfer, geschlossene und gelochte
Platten, eine geneigte Ebene, eine dunkle Szene ohne Licht und eine
vollständig raue Szene mit IBL. Der letzte Test vergleicht die Bilddaten
mit ein- und ausgeschaltetem SSR byteweise.

```powershell
python tests/webgpu_gallery_cases.py prepare out/gallery/checkcases
python tests/webgpu_gallery_cases.py capture out/gallery/checkcases
python tests/webgpu_gallery_cases.py measure out/gallery/checkcases
```

## Messstand vom 26. Dezember 2026

Chrome mit NVIDIA Turing auf der GTX 1660, kein Softwareadapter.
Die Aufnahme verwendet 960 × 540 Pixel und RGBA8 nach AgX und
sRGB-Kodierung. Die beiden Kontrollgrößen sind 540 × 960 und 959 × 539.
Jede Messreihe hat 480 fortlaufende Bilder. Die Rohdaten liegen lokal
unter `out/gallery`, teilweise verlustfrei als `960x540.rgba.zip`.
Die unkomprimierten Dateien wurden vor dem Entfernen byteweise mit dem
jeweils entpackten Inhalt verglichen.

Die erste Browser-Matrix `browser` umfasst alle acht Kombinationen und
zusätzlich die Maskenwahl 15. Diese frühe Messung entstand vor den
Korrekturen an Umgebungslicht und GI. Die vollständige Desktop-Matrix
liegt in `gallery2`. Die folgenden Werte für WebGallery vergleichen
spätere Durchläufe. MAE und p95 beziehen sich auf die absoluten
RGB-Kanalabweichungen im **ersten Bild** auf einer Skala von 0 bis 255.
Die Einträge zeigen den Verlauf der Entwicklung. Die abschließende
Matrix aus dem echten Editor-Export folgt unten.

| Szene und Browser-Aufnahme | Referenz | MAE | p95 |
|---|---|---:|---:|
| Sonne und Schatten, `revised/001` | Vulkan 001 | 0,568 | 2 |
| Sonne und Schatten, `revised/001` | DX11 001 | 0,568 | 2 |
| IBL und SSR, `sky-new/011` | Vulkan mit IBL 011 | 0,636 | 2 |
| IBL und SSR, `sky-new/011` | DX11 mit IBL 011 | 0,630 | 2 |
| GI, `multi/111` | Vulkan 111 | 1,483 | 5 |
| GI mit getrennten Intervallen, `multi/1111` | Vulkan 111 | 1,439 | 5 |

Die Sonne war in der ersten Schattenversion korrekt positioniert. Die
Umgebungsfarbe stammte jedoch aus einer abweichenden Voreinstellung.
Die Verwendung der Szenenwerte reduzierte die MAE von 10,208 auf 0,568.
Bei GI fehlte zunächst der zweite Lichtweg über die rote Wand. Getrennte
Berechnungen des reflektierten Lichts und die Berücksichtigung des
breiten Glanzanteils senkten die MAE von 5,439 auf 1,439.

Die maximale mittlere Änderung zwischen aufeinanderfolgenden Bildern
in `multi/1111` betrug während der Kamerafahrt 0,045 auf der Wand,
0,035 auf dem Boden und 0,489 im Schatten der roten Wand. In Ruhe und
nach dem Anhalten war sie in allen fünf gemessenen Bereichen null.
Wenn der Würfel den Bereich am Pfosten verdeckt, ändert sich dessen
Messwert um bis zu 10,219 Stufen, gegenüber 6,863 auf Vulkan und
6,765 auf DX11. Der Bereich ist dabei nicht durchgehend sichtbar.

### Room 2

Die gemeinsame Vorlage stammt aus der Kopie des Desktop-Regressionsprojekts.
Die Wände und der Boden verwenden einfarbiges Material. Die Kamera
verwendet 60° vertikales Sichtfeld und feste Belichtung EV 0,5.
Der Durchlauf `room-overlap/1111` enthält den korrigierten
Intervallübergang aus `1826460`. Die später explizit gesetzten
Umgebungswerte in WebGallery ändern diese Raumaufnahme nicht.
Die Tabelle zeigt Bild 119 sowie je Phase die größte mittlere absolute
Änderung von einem Bild zum nächsten für die verfolgten Oberflächen.

| Fläche | Web | Vulkan | DX11 | Web Ruhe | Fahrt | Stopp | Objektbewegung |
|---|---:|---:|---:|---:|---:|---:|---:|
| Wand | 69,68 | 71,76 | 74,03 | 0 | 0,056 | 0 | 0,114 |
| Boden | 78,45 | 80,82 | 82,68 | 0 | 0,053 | 0 | 0,051 |
| Decke | 69,05 | 78,43 | 80,39 | 0 | 0,110 | 0 | 0,136 |

Einzelstrahlen nahe der Punktlichtquelle erzeugten zuvor helle Flecken
auf dem Boden. Nach der Flächenintegration waren diese in der Folge
nicht mehr sichtbar. Ohne die weiteren Reflexionen lag die Decke bei
54,62. Sie bleibt in der letzten Aufnahme rund neun Stufen dunkler als
bei Vulkan. Der Schatten des Würfels ist in Bild 479 trotz Filter noch
kantiger. Die Projektion der Bodentextur und die maskierte Farbmischung
am Durchgang wurden in der Browser-Kopie geprüft.

Im Raum war die erste Ausgabe nach 4,14 s bereit. Der Abstand zwischen
Einreichungen betrug im Median 82,5 ms und am 95. Perzentil 87,2 ms.
Für WebGallery mit GI waren es 1,66 s sowie 6,9 und 7,3 ms. Der Renderer
meldete jeweils 105 739 264 Byte für Bildtexturen. Hinzu kommen Geometrie,
Materialien, BVH, Cache, Wasm und der Speicher des Browsers.

### Grenzen der Abnahme

Das Basisprofil bleibt die Voreinstellung. Die GI-Ausgabe ist experimentell.
Die Flächenintegration ersetzt keine vollständige Portierung des
Desktop-Surface-Cache. Die beiden Entfernungsintervalle sind eine
vereinfachte Variante der Radiance Cascades. Die SSR-Suche ist linear.
Der direkte Shader für Beleuchtung und Reflexionen ist in WGSL geschrieben.
Die Material- und Schattenvarianten laufen über DXC und Tint.

Die folgenden Tests decken konkrete Szenen und Kamerawege ab. Die
vollständige Freigabe aller Materialgraphen sowie zusätzliche
Kontaktschatten stehen noch aus. Partikel, vollständige
Desktop-Nachbearbeitung und komplexe Materialeffekte sind ausgenommen.
Ein echter HTTPS-Test auf einem Telefon steht aus. Aus dem
Hochformatwechsel in Chrome lässt sich keine mobile Freigabe ableiten.

Die isolierten Sonderfälle auf `d7ede0a` und der Shader-Test wurden
erfolgreich ausgeführt. Der Werfer außerhalb des Bildes beschattete
13 580 Pixel, durch die gelochte Platte fielen 50,01 % Licht. Die
raue Szene mit IBL blieb bei Umschalten von SSR bytegleich. Die dunkle
Szene und die geneigte Ebene erfüllten die Grenzwerte. WebBounce und
WebOrbit liefen erneut in getrennten Kopien mit dem Basisprofil.
WebBounce registrierte einen Sprung über 217 Pixel und einen Ton mit
Spitzenpegel 0,413. Die Wertung blieb nach dem Neuladen erhalten.
WebOrbit bestätigte die beiden Drehrichtungen und die Touch-Umkehr.

### Gezielte Bewegungs- und Beleuchtungsprüfungen

Die Testvorlage erzeugt acht isolierte Szenen mit festem Skript. Sie
verwendet die Geometrie aus WebGallery und die HDR-Umgebung aus dem
DemoProject. Die beiden Gelenke des Testkörpers sind in einer generierten
glTF-Datei gewichtet. Die Vorlage gehört ausschließlich zu den Tests.

```powershell
python tests/webgpu_probes.py prepare out/gallery/checkmotion
python tools/web_export.py out/gallery/checkmotion --quality --effects 15
$env:GALLERY_PROBES = "all"
node tests/webgpu_gallery.cjs out/gallery/checkmotion/Build/Web out/gallery/motion
Remove-Item Env:GALLERY_PROBES
python tests/webgpu_probes.py measure out/gallery/motion
```

Der Durchlauf `motion` umfasste 18 Folgen. Mit `GALLERY_PROBES` lässt
sich auch eine kommagetrennte Auswahl der Namen anfordern.

| Folgen | Beobachtung |
|---|---|
| `switch`, `reload` | Nach dem Ausschalten der Sonne waren acht Bilder vollständig schwarz. Das erneute Einschalten stellte das Ausgangsbild pixelgenau wieder her. Nach Entfernen des Würfels blieb die Ausgabe konstant. Der Weg über Mirror und Chart zurück zu Switch ergab keine abweichenden Farbkanäle. |
| `chart` | Sieben Felder mit linearer Strahldichte von 0 bis 8 ergaben 0, 33, 128, 174, 202, 224 und 248. Das entspricht der AgX-Referenz. Der darüber gezeichnete türkise Text behielt seine Farbe. |
| `divider`, `dividerSingle` | Geschlossene Trennwand vor einer leuchtenden Fläche. Die zwei Intervalle ließen vor der Korrektur bis zu 20 Stufen Licht durch. Das nahe Intervall überlappt jetzt den Abstand der Probenursprünge. Beide Varianten blieben geschlossen bei 0. Nach Entfernen der Wand betrug der Mittelwert des GI-Diagnosebilds 45,04 und 44,86. |
| `pose`, `silhouette` | Der obere Teil des Körpers bewegt sich über das zweite Gelenk. Über alle 33 Bilder lag die Kante des Schattens in der Messzeile weniger als 1,6 Pixel von der geometrischen Projektion entfernt. Rückweg und Hinweg waren pixelgleich. |
| `mirror`, `plain`, `reflected` | Beim Entfernen eines verdeckenden Würfels stieg das mittlere SSR-Treffergewicht im Messfenster von 119 auf 233 von 255. Am oberen Rand blieb die Ausgabe mit SSR identisch zur IBL-Referenz ohne SSR. |
| `splits`, `crossing`, `movingSplits`, `movingShadows` | Die Kamera durchquerte alle vier Kaskaden und den Übergang in die unbeschattete Ferne, einmal mit ruhendem, einmal mit bewegtem Würfel. Alle vier Folgen mit je 241 Bildern ergaben auf dem Rückweg dieselben Pixel in Sichtbarkeits- und Kaskadenbild. |
| `point`, `pointUnshadowed`, `spot`, `spotUnshadowed` | Der aktivierte Punktlichtschatten verdunkelte 17 464 Pixel um mehr als zehn Stufen im Rotkanal. Beim Spotlicht waren es 6151 Pixel. Die ruhenden Bilder blieben unverändert. |

Zusätzlich zum Rückwärtsvergleich folgen drei Messpunkte auf dem Boden
dem Kernschatten des Würfels. Sie blieben an allen inneren Übergängen
vollständig beschattet. Die Sichtbarkeit stieg im äußeren Übergang über
mindestens zehn Zwischenwerte bis zur vollen Beleuchtung.

### Abschlussprüfung des Editor-Exports

Der Vulkan-Editor exportierte WebGallery mit dem Renderer aus `1826460`
nach `out/gallery/job-vulkan-export-final/WebGallery/Build/Web`.
Chrome auf der GTX 1660 lud zuerst die unveränderte Startseite ohne
URL-Optionen. Die Konsole bestätigte alle vier ausgewählten Funktionen.
Die acht weiteren Folgen verwendeten denselben Export mit den Masken
0 bis 7. Alle neun Durchläufe in `out/gallery/editor-final` haben 480
aufeinanderfolgende Bilder und beide Größenwechsel bestanden. Für die
vier GI-Masken mit URL-Optionen bestand auch die Prüfung der acht
Referenzstrahlen. Das ergibt 4320 Bilder und 21 600 Messzeilen für die
fünf verfolgten Flächen.

```powershell
$web = "out/gallery/job-vulkan-export-final/WebGallery/Build/Web"
$dest = "out/gallery/editor-final"
$env:GALLERY_EMBEDDED = "1"
node tests/webgpu_gallery.cjs $web $dest 15 480
Remove-Item Env:GALLERY_EMBEDDED
$env:GALLERY_RAYS = "1"
node tests/webgpu_gallery.cjs $web $dest 0,1,2,3,4,5,6,7 480
Remove-Item Env:GALLERY_RAYS
Get-ChildItem $dest -Directory | ForEach-Object { python tests/gallery_stability.py $_.FullName }
```

Der direkte Start mit Profil 15 benötigte 1,92 s bis zur ersten Ausgabe.
Der Median der Abstände zwischen Einreichungen war 6,9 ms, das 95.
Perzentil 7,3 ms. In Bild 0 betrug die MAE gegenüber Vulkan 111
1,466 Stufen, p95 war 5. Für 001 betrug die MAE zu Vulkan 001
0,569 und p95 war 2. Während der Kamerafahrt im Profil 15 lagen die
maximalen mittleren Schritte auf Wand, Boden, Wandschatten und
Reflexionsfläche bei 0,047, 0,037, 0,310 und 0,051.

In der Ruhephase blieben alle fünf Flächen in allen neun Folgen
unverändert. Nach dem Anhalten zeigten die Masken 100 und 110 mit GI
ohne Sonnenschatten bis Bild 250 eine geringe Änderung durch die
GI-Historie. Ihr Maximum betrug im Flächenmittel 0,008 Stufen und
am einzelnen Messpunkt weniger als eine Stufe. Danach sowie bei den
sieben anderen Masken war der gemessene Unterschied null. Der
Profilvergleich mit WebGallery ohne IBL wird durch die separate
SSR-Prüfung mit IBL ergänzt.
