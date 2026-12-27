# KROM – Asset-Pakete und GPU-Texturkompression

**Status** Die [Paketphase und Messwerkzeuge](ASSET_PACKS.md) sind im isolierten Entwicklungszweig implementiert. Die Option ist standardmäßig aus. Vergleichsmessungen und Bildabnahme sind offen. Die [GPU-Texturkompression](GPU_TEXTURES.md) ist als unabhängige Exportoption für die Prüfung verfügbar und ebenfalls standardmäßig aus. Alle Werte unter „Ziele“ sind vorgeschlagene Freigabekriterien.

## Reihenfolge und Entscheidungen

1. **M0** Messungen und gemeinsames Inhaltsverzeichnis für Windows und Web.
2. **P1–P2** Verlustfreie Pakete auf Windows und vollständige Lesepfade. Das ist die erste separat nutzbare Version.
3. **P3** Webauslieferung mit kleinen Startpaketen und optionalem Brotli. P3 kann nach M0 unabhängig vom Windows-Reader beginnen.
4. **T1–T3** Texturen beim Export vorbereiten, auf DX11 und Vulkan prüfen, danach WebGPU mit geprüftem Ersatzformat ergänzen. T1 benötigt nur M0.
5. **K1** Alle Kombinationen messen und je Profil einzeln freigeben. Builds auf dem Entwicklungsrechner seriell mit `-j2`, MSVC `/MP1`, Emscripten und Binaryen maximal zwei Worker.

Priorität für den ersten Webstart hat die Datenmenge der Startszene. Eine kleine 2D-Szene soll keine 3D-Modelle und Umgebungen anderer Szenen laden müssen. Priorität für 3D ist weniger belegter Texturspeicher bei stabiler Darstellung. Ein FPS-Gewinn ist keine Voraussetzung.

## M0 – Ausgangslage und Messung

- Der bisherige Windows-Export kopiert Assets in [KromEditorApp.cpp](../app/KromEditorApp.cpp). Der Webexport ermittelt Referenzen in [web_assets.py](../tools/web_assets.py) und bildet in [web_export.py](../tools/web_export.py) bereits mehrere Datenpakete. Diese Teilung begrenzt die Dateigröße, der bisherige HTML-Start lädt aber sämtliche Pakete.
- Historischer Vergleich aus dem geprüften DemoProject-Export mit 166 identischen Spieldateien und 23 ZIP-Einträgen, insgesamt 254.689.050 Byte entpackt und 186.614.616 Byte als ZIP. Das ist kein Messwert für den Browsertransfer. Für jeden Lauf Commit, Projektstand, Startszene, Profil, Treiber und Geräte aufzeichnen.
- Ein gemeinsamer Exportbericht listet je logischem Asset-Pfad Quellhash, direkte Abhängigkeiten, verwendende Szenen, Rolle, Varianten, ursprüngliche Größe, Exportgröße und Paket. Szenenreihenfolge und Ausschlüsse des Projekts gelten auf allen Plattformen. Eine Quelle der Abhängigkeitsregeln, als Werkzeug aufrufbar für beide Exporte. Keine Python-Abhängigkeit im fertigen Windows-Spiel.
- Ermitteln und testen: Prefabs, Materialgraphen, UI, Schriften, Sprites, Sound, eingebettete und externe glTF-Daten, Controller, Modell plus `.clips`, IBL und dynamische Pfade. Bestehende Zusatzmuster aus `web-assets.json` kompatibel einlesen. Bei unbekannten Laufzeitpfaden zunächst konservativ aufnehmen und im Bericht ausweisen. Keine projektabhängigen Ausnahmen.
- Pro Profil identische Messläufe mit leerem und warmem Cache. Mindestens fünf Starts und zehn Szenenwechsel, Einzelwerte und Median veröffentlichen. Für fortlaufende Frames und Lesevorgänge zusätzlich p95. Messen: Exportzeit, tatsächliche HTTP-Bytes bis zur ersten bedienbaren Szene und insgesamt, Ladezeit, CPU-Entpackzeit, RAM-Spitze, Upload-Bytes, Texturbelegung und Framezeiten. Tatsächliche VRAM-Messwerte und rechnerische Nutzdaten getrennt ausweisen.

## P – Verlustfreie Asset-Pakete

| Schritt | Umsetzung | Abnahme |
|---|---|---|
| P1 – Format und Werkzeug | Versioniertes, nur lesbares `.pak` mit Pfadindex, 64-Bit-Offsets, Größen, Codec pro Block und Prüfsummen. Getrennt lesbare Blöcke, kleine Assets gruppieren. Erst unkomprimiert, dann Zstd gegen diesen Stand messen. 256 KiB und 1 MiB als Startwerte vergleichen. | Identische Eingaben ergeben bytegleiche Pakete. Alle extrahierten Daten stimmen mit den Quellen überein. Tests für leere Dateien, Unicode, Duplikate, Pfadkonflikte, beschädigte Indizes, abgeschnittene Blöcke und Größenlimits. |
| P2 – Windows-Laufzeit | Paketleser hinter [IFilesystem](../include/platform/IFilesystem.hpp) einbinden. Lesen, Auflisten, Dateistatus und Existenz aus demselben Index. Lose Dateien für Editor und Hot Reload beibehalten. Direktzugriffe über Dateisystem und Streams aufspüren, etwa [Modellclips](../addons/mesh_renderer/MeshRendererSerialization.cpp). Importer über Speicher oder Leseschnittstelle versorgen. | Export in leerem Verzeichnis ohne Quellprojekt und lose Assets starten. Vulkan und DX11 müssen Szenenwechsel, Animationen, UI, Audio und Spielstände beherrschen. Beschädigte Daten führen zu einer verständlichen Fehlermeldung. |
| P3 – Web | Dieselben logischen Gruppen über die vorhandenen Webpakete ausliefern. Erst Startszene und gemeinsame Abhängigkeiten einhängen. Weitere Pakete vor dem Szenenwechsel asynchron laden, Abhängigkeiten vollständig bereitstellen, dann Szene aktivieren. Vorladen, Fortschritt, Wiederholen und Abbruch ermöglichen. | Beim Start kein Abruf exklusiver Folgeszenen. Auf gemeinsam genutzte Inhalte nur einmal zugreifen. Bei Netzfehler bleibt die aktuelle Szene spielbar. Test mit eigenem Server und statischer Hosting-Konfiguration im eingebetteten Browser. |

### Regeln für Komprimierung und Betrieb

- **Windows** Zstd als erster Kandidat. Blöcke roh lassen, wenn der Gewinn unter 5 % liegt. LZ4 nur ergänzen, falls Messungen bei zeitkritischen Zugriffen einen Vorteil gegenüber Zstd und rohen Blöcken zeigen. Decoder-Lizenzen, Plattformen und Buildaufwand vor Übernahme prüfen.
- **Laufzeit** Unabhängige Leseaufträge über das vorhandene Jobsystem. Doppelte Anfragen zusammenführen, Entpackcache mit festem Speicherbudget, laufende Aufträge beim Projektwechsel sauber beenden. Spielstände, Logs, Shadercache, ausführbare Dateien und DLLs bleiben außerhalb der schreibgeschützten Archive.
- **Web** Brotli zunächst als HTTP-Inhaltskodierung mit passenden Server-Headern prüfen. Für Hosts ohne konfigurierbare Header zuerst normale, geteilte Dateien beibehalten. Optionale explizite Dekompression im Web-Loader nur nach Messung von Download, Startzeit und Spitzen-RAM. Niemals doppelt entpacken. Das Upload-ZIP ist eine separate Ebene.
- **Hosting** Die bestehende Aufteilung mit Zielgröße 128 MiB erhalten. Vor ZIP-Erstellung Einzeldateien, Gesamtumfang, Pfadlänge, Dateizahl und `index.html` im Wurzelverzeichnis prüfen. Eine einzelne zu große Quelle muss vor Veröffentlichung aufgeteilt oder gemeldet werden. Eine reine ZIP-Komprimierung behebt dieses Problem nicht.
- **Cache und Updates** Inhaltsbasierte Schlüssel aus Quelldaten, Abhängigkeiten, Werkzeugversion und Profil. Geänderte Gruppen gezielt erneuern. Neue Ausgabe zuerst vollständig prüfen, danach Manifest umschalten. Alte Ausgabe bei Fehler erhalten.

## T – GPU-Texturkompression

### T1 – Rollen und Offline-Import

[AssetRegistry.hpp](../include/assets/AssetRegistry.hpp), [AssetPipeline.cpp](../src/assets/AssetPipeline.cpp) und [TextureFormatUtils.hpp](../include/renderer/TextureFormatUtils.hpp) enthalten schon Format- und Größenlogik. Diese erweitern. Quellbilder bleiben unverändert. Encoder nur im Exportwerkzeug einsetzen. Für den ersten Versuch einen CPU-Encoder für BC7/BC5 anhand von Lizenz, reproduzierbarer Ausgabe, Qualität und Laufzeit auswählen.

| Inhalt | Erster Kandidat | Qualitätsregel |
|---|---|---|
| Albedo und Farbtexturen | BC7 sRGB | Mips im linearen Farbraum filtern. Farbverläufe und dunkle Flächen prüfen. |
| Tangenten-Normalen | BC5 UNORM linear | XY speichern, Z rekonstruieren, renormalisieren. Y-Konvention erhalten. Nur wenn positives Z und keine weiteren Nutzkanäle vorausgesetzt werden können. |
| Rauheit, Metall, AO, Masken | BC4 bei Einzelkanal, sonst BC7 linear oder Original | Kanalbelegung und Wertebereich erhalten. Glanz, SSR und Alpha-Test gesondert vergleichen. |
| Schrift, UI, Pixelgrafik, präzise Daten, HDR/IBL | Originalformat | Vorerst von verlustbehafteter Kompression ausnehmen. |

Rolle aus Materialbelegung und Importoptionen ableiten. Mehrfach verwendete Bilder bei unterschiedlicher Semantik getrennt verarbeiten. Mips vor der Kompression erzeugen, Alpha-Abdeckung und Normalenrichtung erhalten. Cache-Schlüssel enthalten Rolle, Farbraum, Mip-Regel, Encoder, Qualität und Zielprofil. Pro Textur bleibt ein expliziter verlustfreier Modus verfügbar.

### T2 – Gemeinsamer Desktop-Pfad

1. [DX11](../addons/dx11/DX11Converters.cpp) ordnet BC5 und BC7 bereits zu. Im [Vulkan-Konverter](../addons/vulkan/VulkanConverters.cpp) ist BC5 vorhanden, BC7 linear und sRGB fehlen. Gerätefähigkeiten, aktivierte Features, Filterbarkeit und Uploadpfade beider Backends prüfen. Die Formatwahl gehört in die gemeinsame Pipeline.
2. Blockmaße auf 4×4 aufrunden. Zeilenabstand, Mip-Offsets, Array-Layer und letzte kleine Mips testen, einschließlich 1×1, 3×5 und ungerader Auflösungen. Auch bei vorhandenen Format-Enums einen echten Upload mit Abtastung und Readback prüfen.
3. Die bestehende BC5-Shader-Variante und [Renderer-Tests](../tests/test_renderer.cpp) wiederverwenden. Vor Auswahl einer Variante die passenden Nutzdaten sichern. Der bisherige Fehlerfall ohne RGB-Ersatz in der AssetPipeline darf im Export nicht auftreten. Für inkompatible Geräte ein kompatibles Quellformat oder einen getesteten Decoder liefern. Auch CPU-Leser von Alpha, GI und Materialdaten prüfen.
4. Größenbeispiel für 2048×2048 ohne Mips: RGBA8 benötigt 16 MiB, BC7 oder BC5 je 4 MiB. Das sind 75 % weniger Nutzdaten gegenüber RGBA8. Gegenüber RG8 beträgt die Ersparnis 50 %. GPU-Speicher, Paketgröße und HTTP-Bytes separat messen.

### T3 – WebGPU und mobile Geräte

- [Device.cpp](../addons/webgpu/Device.cpp) und [Quality.cpp](../addons/webgpu/Quality.cpp) einschließlich eigener Textur- und Mip-Pfade prüfen. Komprimierte Formate nur nach erfolgreicher Geräteabfrage und Aktivierung verwenden. Vorbereitete Mips direkt hochladen.
- BC auf kompatiblen Geräten mit der unkomprimierten Referenz vergleichen. Für Mobilgeräte ASTC und ETC2 sowie KTX2/Basis als mögliche Transportlösung separat bewerten. Nur die tatsächlich benötigte Variante laden. Eine große BC-Datei kann den Download gegenüber PNG vergrößern.
- Bei fehlender Unterstützung den bisherigen Bildpfad verwenden. Echtes Android- und iOS-Gerät separat prüfen, bevor das jeweilige Mobilprofil als freigegeben gilt.

## K1 – Gemeinsame Abnahme und Rückkehr zum bisherigen Verhalten

Vier Kombinationen testen: lose Originale, nur Paket, nur GPU-Kompression, beides. Dieselbe Kamerafahrt, Auflösung, Belichtung, Zufallsfolge, Beleuchtung und Simulationsschritte verwenden. Erst nach abgeschlossener Shaderkompilierung messen. DX11-Kaltstart separat protokollieren.

- **Funktion** DetriZ für Schrift, Start und Eingabe, Scene 2D für Sprite-Animationen und Transparenz, Room 2 für Skinning, Material, GI und SSR. WebGallery und eine Testkopie mit großen gleichmäßigen Wand- und Bodenflächen ergänzen. Testprojekte dienen ausschließlich der Prüfung.
- **Bildstabilität** Vulkan und DX11 jeweils vorher und nachher, für WebGPU dieselbe Folge zusätzlich. Je 120 Bilder mit ruhender Kamera, langsamer Fahrt, nach dem Anhalten und mit bewegtem Objekt. Fehlerbilder, zeitliche Helligkeitsänderung pro Fläche, Spitzenwerte und Reflexionskanten auswerten. Vorhandene Artefakte vorab dokumentieren. Sichtbares Flimmern, Flecken oder instabile Reflexionen sperren die betroffene Optimierung unabhängig von der Geschwindigkeit.
- **Ziele für den ersten Vergleich** Verlustfreie Pakete müssen alle Daten exakt reproduzieren. Für die Texturgruppe mindestens 50 % weniger GPU-Nutzdaten gegenüber der jeweiligen Ausgangsbelegung anstreben. Mehr als 5 % Verschlechterung bei Startzeit oder p95-Framezeit nach Wiederholungsmessung untersuchen und vor Standardaktivierung beheben. Bei unverändertem Downloadvolumen prüfen, ob der zusätzliche Decoder gerechtfertigt ist.
- **Freigabe** Zwei unabhängige Exportoptionen, beide anfangs aus. Pro Zielprofil Messbericht, bekannte Grenzen und Rückfallpfad festhalten. Bestehende Projekte ohne Migration öffnen. Für die Rückkehr zum alten Verhalten reicht ein neuer Export mit deaktivierter Option.

**Erstes umsetzbares Arbeitspaket** M0 und ein unkomprimierter P1-Prototyp mit vollständigem Bytevergleich. Danach lässt sich die Wirkung der Komprimierung unabhängig vom neuen Datei-Lesepfad messen.
