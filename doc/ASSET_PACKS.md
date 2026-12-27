# Verlustfreie Asset-Pakete

Die optionale [GPU-Texturkompression](GPU_TEXTURES.md) lässt sich unabhängig davon ein- und ausschalten.

## Exportwerkzeug

Ab Python 3.11 im Engine-Verzeichnis ausführen. Die Ausgabe für einen Test immer in einem eigenen, leeren Staging-Verzeichnis erzeugen.

    python -B tools/web_assets.py projects/DemoProject --web
    python -B tools/asset_pack.py projects/DemoProject --stage out/asset-test/demo --codec zstd --block 262144
    python -B tools/asset_pack.py <Pfad-zur-pak-Datei>
    python -B tools/asset_pack.py projects/DemoProject --stage out/asset-test/loose --loose

Der vierte Aufruf erzeugt die lose Vergleichsausgabe aus derselben Dateiauswahl samt Bericht. Der erste Aufruf liefert die gemeinsame Abhängigkeitsliste (ohne --web für Windows). Der zweite erzeugt Content/*.pak, asset-report.json und zuletzt krom-project.json. Bestehende Pakete lassen sich mit --previous <altes-Content-Verzeichnis> wiederverwenden. Vor Veröffentlichung werden auch Cachetreffer blockweise gelesen und mit jedem Quellbyte und SHA-256 verglichen. Für Zstd wird auf dem Exportrechner das Python-Modul zstandard, Python 3.14 mit compression.zstd oder libzstd benötigt. KROM_ZSTD_LIBRARY kann einen absoluten Bibliothekspfad angeben. --codec raw funktioniert ohne Zusatzmodule. Das Spiel benötigt kein Python.

## PAK v1

Little Endian, ungepaddet. Der 40-Byte-Header enthält KROMPAK und Byte 1, Blockgröße und Dateizahl (je u32), Indexposition und Indexlänge (je u64), Blockzahl und CRC32 (je u32). CRC32 nach zlib über die ersten 36 Bytes gefolgt vom Index. Davor liegen ab Byte 40 die direkt aufeinanderfolgenden Nutzdatenblöcke. Der Index endet exakt am Dateiende.

* Je Datei logischer Start, Länge (je u64), UTF-8-Länge (u16), relativer Pfad mit Schrägstrichen. Die nach Pfad sortierten Dateien bilden einen lückenlosen Bytestrom. Leere Dateien belegen keinen Platz.
* Anschließend je Block absolute Position (u64), gespeicherte Länge, entpackte Länge, Codec (0 roh, 1 Zstd), CRC32 gespeichert und CRC32 entpackt (je u32). Zstd Stufe 3 ab 5 % Ersparnis. Alle Blöcke außer dem letzten sind entpackt 256 KiB bzw. 1 MiB groß.
* Grenzen je Paket sind 64 MiB Index, 500.000 Dateien, 1024 Bytes pro Pfad und 2 GiB minus ein Byte pro Datei. CRC32 erkennt Beschädigungen und ist keine Signatur. Bei gemeinsam genutzten Blöcken wird exportBytes anteilig nach Rohgröße verteilt. Die Paketgröße enthält zusätzlich Header und Index.

## Erster Werkzeugvergleich

DemoProject im isolierten Worktree, Basis a1c73eb, unveränderte Szenenliste ab Room 2. 245 Dateien mit 313.713.245 Quellbytes, byteweise geprüft. Einzelmessung, keine Laufzeitfreigabe. Die CPU-Zeit bezieht sich nur auf das Entpacken im Python-Verifizierer.

| Codec | KiB | Bytes inkl. Index | Export mit Prüfung (s) | Decoder CPU (ms) |
|---|---:|---:|---:|---:|
| roh | 256 | 313759443 | 11,39 | 0 |
| roh | 1024 | 313734271 | 11,96 | 0 |
| Zstd | 256 | 263767568 | 16,23 | 469 |
| Zstd | 1024 | 265595861 | 15,78 | 359 |

Der kleinere Zstd-Block liefert hier die kleinste Ausgabe. Das Werkzeug verwendet ihn für den ersten Laufzeitvergleich.

## Editor und Windows

In den Projekteinstellungen unter Build „Asset-Pakete (Windows und Web)“ wählen und die Einstellungen speichern. Das Feld `settings.assetPacks` hat den Standardwert `false`. Windows wählt die Pakete nur, wenn der veröffentlichte Export eine Liste `assetPackages` enthält. Ein erneuter Export mit deaktivierter Option liefert wieder lose Dateien. Ein vorhandener Export bleibt nach erfolgreichem Warm-up als Verzeichnis mit `.previous-` und Zeitstempel erhalten. Bei einem Fehler bleibt das bisherige Ziel erhalten. Das Kopieren des Eingabestands findet wie beim bisherigen Export vor dem Build statt. Die anschließende Paketbildung läuft mit Fortschrittsanzeige und Abbruchmöglichkeit.

Die Python-Werkzeuge liegen im Quellbaum und im installierten SDK unter `tools`. Der Editor sucht Python im PATH, danach im lokalen Emscripten-SDK. Im Modus `--codec auto` (Standard) verwendet er bei fehlender Zstd-Bibliothek rohe Blöcke mit Loghinweis. `--codec zstd` verlangt die Bibliothek. Der Windows-Decoder Zstandard 1.5.7 ist statisch eingebunden, siehe [Lizenz](../licenses/Zstandard.txt) und [Herkunft](../third_party/zstd/README.md).

Unter `Content` wird nur der Paketindex sichtbar. Alle anderen Pfade bleiben im normalen Dateisystem. Der Reader verwendet zwei Worker des KROM-Jobsystems für unabhängige Blöcke, teilt laufende Anfragen und hält bis zu 32 MiB entpackte Blöcke im LRU-Cache. Laufende Lesezugriffe werden vor dem Austausch des Mounts abgeschlossen. Ein ungültiger Index beendet das Laden vor dem Projektwechsel. Ein beschädigter Block wird beim Zugriff gemeldet. Scriptcode mit eigenem `std::ifstream` für Projektdateien muss `engine::platform::StdFilesystem` oder `engine::platform::AssetInput` verwenden. Spielstände, Logs und Shadercache gehören außerhalb von `Content`.

Unter Windows werden unbekannte Laufzeitdateien separat mit dem Grund `unclassified runtime path` erfasst. Das Webprofil folgt den Referenzen in Szenen, Prefabs, UI, Materialgraphen, Controllern, glTF und zugeordneten Skripten. Bei erkannten dynamischen Aufrufen werden die Dateien der jeweiligen Klasse konservativ aufgenommen. Frei programmierte Dateipfade lassen sich statisch nicht vollständig erkennen. Für weitere Einstiege kann `web-assets.json` im Projektordner eine Liste relativer Muster wie `["Sprites/runtime/*.png"]` enthalten. Diese expliziten Einstiege gelten in allen Szenen. Bei Web-Exporten bleibt das Standardverzeichnis `Assets` erforderlich.

## Web und HTTP

Aus einem gespeicherten Testprojekt mit vorhandenen Bindings und eingerichteter Web-Toolchain ausführen. Die Buildbefehle innerhalb von web_export.py verwenden -j2 und begrenzen Emscripten und Binaryen auf jeweils zwei Worker.

    python -B tools/web_export.py <Projekt> --bindings-refreshed --asset-packs --zip
    python -B tools/web_export.py <Projekt> --bindings-refreshed --no-asset-packs
    node tools/web_host.cjs <Projekt>/Build/Web
    node tools/web_host.cjs <Projekt>/Build/Web --brotli

Ohne CLI-Override gilt die Projekteinstellung. `--scene <Name>` erstellt wie bisher eine Vorschau für nur eine Szene. Ein vollständiger Export behält die Szenenreihenfolge. Der Loader startet nur die Gruppen der ersten Szene. Dateien derselben Szenenmenge landen gemeinsam in `.data`-Teilen mit Zielgröße 128 MiB. Ein einzelnes größeres Asset bleibt bis 200 MB ganz. Die vor dem Upload geprüften [itch.io-Grenzen](https://itch.io/docs/creators/html5#zip-file-requirements) sind 500 MB entpackt, 200 MB je Datei, 1000 Dateien und 240 Zeichen je Pfad. `index.html` muss im Stamm liegen. `--zip` erzeugt zusätzlich `Build/Web.zip`.

`LoadScene` und `LoadSceneAdditive` liefern bei fehlenden Paketen ein vorgemerktes Handle. Nach vollständigem Download erfolgt die Aktivierung im nächsten Frame. `LoadSceneAsync` lädt vor, `IsSceneReady` und `ActivateScene` bleiben verfügbar. Während eines Netzfehlers läuft die alte Szene weiter. Über die Oberfläche lassen sich fehlgeschlagene Anfragen wiederholen oder ein Szenenwechsel abbrechen. Die HTML-Integration stellt auch `Module.kromPacks.preload(name)`, `progress(name)`, `retry(name)` und `cancel(name)` bereit. Fortschritt wird in entpackten Byte gemeldet. Bereits eingebundene Gruppen verbleiben bis zum Seitenwechsel im virtuellen Dateisystem.

Der lokale Testserver gibt seine URL aus. Unversionierte Dateien lassen sich über `ETag` und `If-None-Match` erneut prüfen. Unveränderte Antworten erhalten den Status 304. Bei einem Vergleich nach einem Serverwechsel beide Profile neu messen. Mit `--brotli` liefert er geeignete Dateien bei passendem `Accept-Encoding` als `Content-Encoding: br` und mit `Vary: Accept-Encoding`. Der Browser übernimmt die Dekompression. Ohne konfigurierbare Server-Header den gewöhnlichen statischen Export verwenden. Die ZIP-Datei dient ausschließlich dem Upload.

### Separater HTTP-Test der Projektdaten

Testaufbau mit unveränderten Quellen von DemoProject, temporärer Szenenfolge DetriZ, Scene 2D, Room 2, Emscripten file_packager und lokalem HTTP-Server. Erfasst sind die Nutzbytes neuer Antworten pro Szene einschließlich Projektkonfiguration, ohne Antwortheader, Player und IBL-Bake. SHA-256 nach HTTP-Dekompression für alle vier Dateien erfolgreich. Dies ist keine Browser-Startmessung.

| Szene | Identität (Byte) | Brotli (Byte) |
|---|---:|---:|
| DetriZ | 738371 | 13954 |
| Scene 2D | 3306625 | 3306638 |
| Room 2 | 79134368 | 67797860 |
| Gesamt | 83179364 | 71118452 |

### Browser-Funktionstest mit WebGPU

Chrome im Headless-Modus, 720 × 450, lokaler statischer HTTP-Server ohne Brotli und ohne Browsercache. Die DemoProject-Testkopie enthielt einen Skripttreiber für Szenenwechsel. Das Qualitätsprofil verwendete Schatten, SSR und GI mit vorbereitetem IBL. Der Server zählte die ausgelieferten Antwortkörper einschließlich HTML und Player, ohne HTTP-Header. Der Lauf prüft die Abruffolge. Zeitmessungen mit fünf Kalt- und Warmstarts stehen separat an.

| Abruf | Bisheriger Webexport (Byte) | Szenenpakete (Byte) |
|---|---:|---:|
| Start in DetriZ | 103554792 | 7333709 |
| Erster Wechsel zu Scene 2D | 0 | 3302478 |
| Erster Wechsel zu Room 2 | 0 | 92915008 |
| Acht weitere Wechsel | 0 | 0 |
| Gesamt | 103554792 | 103551195 |

Die Startszene benötigte 92,9 % weniger Daten. Über alle drei Szenen blieb die Datenmenge nahezu gleich. Im zweiten Versuch provozierte der Testserver zweimal HTTP 503 für ein fehlendes Folgepaket. DetriZ lieferte weiterhin Frames. Abbrechen behielt die Szene bei. Wiederholen lud Scene 2D erfolgreich, anschließend funktionierten Room 2 und die Rückkehr zu DetriZ. Die 23 ZIP-Einträge stimmten byteweise mit der Veröffentlichung überein. Das ist keine Abnahme im eingebetteten Browser eines Hostinganbieters.

## Messreihen und Tests

Nur isolierte Testexporte mit mindestens zwei spielbaren Szenen und Kamera verwenden. Für eine Desktop-Messung die aktuelle Runtime gemeinsam mit Shadern, Lizenzen und DLLs neben `krom-project.json` und `Content` bereitstellen. Auf dem Zielsystem muss das zum Backend passende Shaderwerkzeug verfügbar sein. Keine Szenenautomatik oder Testskripte parallel zum Messfahrer aktivieren.

    python -B tools/asset_benchmark.py <Export>/DemoProject_vulkan.exe out/results/vulkan.json --profile vulkan-pak --device "<GPU>" --driver "<Version>" --commit <Commit>
    python -B tools/asset_benchmark.py <Export>/DemoProject_dx11.exe out/results/dx11.json --profile dx11-pak --device "<GPU>" --driver "<Version>" --commit <Commit>
    node tests/asset_web_benchmark.cjs <URL> out/results/web.json <Commit> "<GPU>" "<Version>"
    python -B tools/asset_benchmark.py --summarize out/results/web.json

Der Desktop-Fahrer nutzt fünf frische Kopien ohne KROM-Shader- und IBL-Cache und je einen zweiten Start in derselben Kopie. Der OS-Dateicache und Treibercaches werden nicht global geleert. Der Einzelaufruf `<EXE> <Pfad-zur-krom-project.json> --asset-benchmark` schreibt `asset-measurements.json` ins Arbeitsverzeichnis. Die Anwendung läuft ohne sichtbares Fenster und ohne Audio bei 960 × 540 im Fenstermodus und unbegrenzter Präsentationsrate. Pro Durchlauf folgen zehn Szenenwechsel in der Projektfolge mit je 120 Framezeiten nach fünf ruhigen Frames ohne ausstehende Shaderjobs. Der Bericht erfasst die Zeit bis zur ersten Bildausgabe und bis zur Shaderbereitschaft. `readMs` umfasst binäre `StdFilesystem::ReadFile`-Aufrufe. Die CPU-Zeit der Zstd-Aufrufe verwendet die begrenzte Zeitauflösung von `GetThreadTimes`. `textureUploadBytes` und `peakTexturePayloadBytes` zählen Uploads und geladene Texturdaten der AssetPipeline. `sampledLocalVideoBytes` ist die beobachtete prozessbezogene lokale DXGI-Speichernutzung über alle Adapter bei den Szenenstarts. Sie umfasst auch andere GPU-Ressourcen. `peakWorkingSetBytes` stammt vom Betriebssystem.

Der Web-Fahrer benötigt Node, Playwright und Chrome mit WebGPU. Er nutzt fünf neue Browserkontexte mit jeweils einem Wiederholungsstart. Er erfasst beim ersten übergebenen Frame und insgesamt die `transferSize` aus Navigation und Resource Timing, dazu einzelne Requests und die Laufzeiten der `.data`-Anfragen. Der Browser schätzt den Headeranteil in `transferSize`. Texturschätzungen berücksichtigen bekannte WebGPU-Formate mit COPY_DST und TEXTURE_BINDING. `peakJsHeapBytes` ist kein vollständiger Prozess-RAM-Wert. Fehlende Messwerte wie physische WebGPU-Belegung bleiben null. Desktop- und Web-Messreihen nach Backend, Treiber, Projekt und Profil getrennt auswerten. Vor Freigabe müssen die Bildfolgen und die unabhängigen Laufzeitmessungen vorliegen.

    python -B -m unittest discover -s tests -p "test_asset_*.py"
    python -B tests/test_web_export.py
    python -B tests/test_web_delivery.py
    cmake --build out/desktop --target krom_asset_reader_tests -j2
    ctest --test-dir out/desktop -R "^asset_packages$" --output-on-failure

Für den Integrationstest des Editors ausschließlich Wegwerfkopien mit vorhandenen Scripts verwenden. Beim Desktop-Test erzeugt der Testtreiber ein eigenes temporäres Projekt. Die Web-Variante startet den Editor-Export für die angegebene Kopie und aktualisiert dort die Bindings. Mit der entsprechenden DX11-Test-EXE wiederholen.

    out/desktop/bin/krom_editor_loading_tests.exe --external-export-only <Testkopie> --asset-packs
    out/desktop/bin/krom_editor_loading_tests.exe --web-export <Testkopie>/krom-project.json --asset-packs --quality

Der Reader-Test wird unter Windows bei verfügbarem Python ab 3.11 konfiguriert. Für MSVC `_CL_=/MP1` setzen. Bei Builds seriell vorgehen.

## Bisheriger Funktionsstand

Ein unabhängiger C++-Readervergleich bestätigte 245 Quelldateien in rohen 256-KiB-Archiven und beiden Zstd-Größen, einschließlich parallelen Lesens und 30 erneuten Einbindungen insgesamt. Der erste Shader-Warm-up mit drei Szenen und ausschließlich Paketen im Projekt-Content endete unter Vulkan nach 75,145 s und DX11 nach 405,084 s erfolgreich. Die fehlende Modellreferenz `Models/cubue.glb` in einem Prefab und der ungültige Partikelshader `kaputt.ps.hlsl` kamen bereits in den losen Quelldaten vor. Die losen Vergleichsläufe dauerten 60,139 s bzw. 326,228 s. Der Paketlauf dauerte in diesem Einzelvergleich rund 25 % bzw. 24 % länger. Beide Ausgaben hatten 636 Shaderdateien gleicher Gesamtgröße. Nebenläufige Buildlast, Reihenfolge und abweichende Dateiauswahl der alten losen Kopie begrenzen die Aussagekraft. Vor Standardaktivierung mit identischer Dateiauswahl ohne Buildlast wiederholen. Diese Warm-up-Zeiten sind keine normalen Startzeiten. Eine Bildfreigabe folgt daraus nicht.
