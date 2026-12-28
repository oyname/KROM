# WebGPU in KROM – Testversion für Linux und Windows

Für den **3D-Qualitätsmodus** mit Schatten, Reflexionen und experimenteller
GI siehe [WebGallery in Chrome](WEBGPU_GALLERY_BROWSER.md). Die folgenden
Beispiele und bisherigen Messungen beziehen sich auf das Basisprofil.

## WebOrbit testen

Im Editor aus dem Quellbaum das Projekt
[WebOrbit](../projects/WebOrbit/krom-project.json) öffnen. Unter **Projekt**
die Aktion **Szene im Browser testen (WebGPU Beta)** wählen. Der Editor
speichert die Szene, aktualisiert die C++-Registrierung, baut das Spiel in
`Build/WebPreview` und öffnet den Standardbrowser. Der lokale Server
lauscht auf einem freien Port von `127.0.0.1` und endet nach zehn Minuten
ohne aktive Vorschau. Bei weiteren Aufrufen lädt der verbundene Tab die neue Szene automatisch. Bei einem Fehler das Build-Protokoll lesen.

Orange dreht sich mit 90 Grad pro Sekunde, Mint mit −45. Beide Werte sind
im Inspector des jeweiligen Objekts unter **Rotate** gespeichert. Der
C++-Standardwert ist 50. Ein Klick, Tippen oder die Leertaste hält die
Bewegung an und setzt sie wieder fort. Bei zwei gleichzeitig gehaltenen
Fingern laufen beide Markierungen rückwärts. Für einen eigenen Test bei Amber
`speedDegPerSecond` auf 45 stellen und erneut die Vorschau starten.
Die Szene beginnt bei jedem Aufruf von vorn.

**Projekt → Szenen und Build → Web exportieren** erzeugt in der Standardeinstellung `Build/Web` mit `index.html`,
`krom.js`, `krom.wasm`, `krom.data`, `project.js`, `project.data`, optional
`resources.js` und `resources.data`, `manifest.json` und `licenses/`.
Den vollständigen Ordner auf einen statischen HTTPS-Server kopieren. Der
Server muss Wasm als `application/wasm` ausliefern. Lokale Dateilinks
funktionieren nicht. Für ein Handy eine HTTPS-Adresse mit gültigem
Zertifikat verwenden. Die Loopback-Vorschau ist nur auf dem PC erreichbar.
Ein vorhandener Export wird vor dem Austausch mit Zeitstempel gesichert.
Ältere Sicherungen belegen zusätzlichen Platz.

Mit der optionalen Einstellung **Asset-Pakete (Windows und Web)** oder
`--asset-packs` enthält der Webexport szenenweise `g-*.data`-Dateien und
den Loader in `index.html`. Er lädt zunächst nur die Gruppen der Startszene.
`asset-report.json` zeigt für beide Modi die Dateien und ihre Zuordnung.
Die [Anleitung zu Asset-Paketen](ASSET_PACKS.md) beschreibt Vorladen,
Abbruch, Wiederholen, das geprüfte Upload-ZIP, Brotli und die Messreihen.

## WebBounce spielen

[WebBounce](../projects/WebBounce/krom-project.json) verbindet die Web-Laufzeit mit
einem C++-Spielskript. Auf den Bildschirm tippen oder die Leertaste drücken.
Der Ball springt hoch. Beim Fallen in der türkisen Zone erneut tippen. Jeder
Treffer zählt einen Punkt. Nach dem Aufprall auf dem Boden beginnt beim
nächsten Tippen eine neue Runde. Die Höhe lässt sich mit dem Feld
`impulse` ändern. Die Anzeige oben stammt aus `Assets/UI/Game.kui`, der
Hinweis unten aus `DrawScreenText`. Der Klickton kommt aus `Audio/click.wav`.

Der Bestwert verwendet `engine::platform::web::Save` und `Load` aus
`platform/WebStorage.hpp`. Diese Funktionen speichern kleine UTF-8-Texte in
`localStorage`. Der Schlüssel umfasst Verzeichnis, Projekt und Slot. Die
Daten sind auch an Browserprofil, Protokoll, Host und Port gebunden. Beim
Wechsel zwischen Vorschau und Server entsteht daher ein eigener Spielstand.
Die Vorschau verwendet bevorzugt denselben lokalen Port pro Projekt. Wenn
ein anderer Dienst diesen Port belegt, weicht sie auf einen freien Port aus.
Im privaten Modus oder bei deaktiviertem Speicher kann der Wert verloren
gehen. Auf Desktop liefert die Web-Schnittstelle keinen gespeicherten Wert.

## Werkzeuge einrichten

### Linux x86_64

Der Quellbaum-Editor verwendet Python 3 (ab 3.10). Benötigt werden Git,
Bash, curl, tar, CMake, Ninja und DXC mit SPIR-V-Unterstützung. DXC kann
im Suchpfad liegen oder über `DXC_PATH` auf die ausführbare Datei zeigen.
Im Hauptverzeichnis einmal `bash tools/setup_webgpu.sh` ausführen. Das
Skript installiert Emscripten, Node, Tint und Emdawnwebgpu unter `out/`.
Der Vulkan-Editor bleibt ein Desktop-Build. Nur das Web-Spiel wird separat
mit Emscripten in `out/web` gebaut.

**Projekt → Szenen und Build** öffnet die gleichnamige Seite der
Projekteinstellungen. Im Abschnitt **Web (WebGPU Beta)** stehen das Profil,
die Effekte und die beiden Aktionen **Im Browser testen** und **Web exportieren**.
Die Aktionen im Fenster verwenden die aktuelle Auswahl. **Übernehmen** speichert
Profil und Effekte in der Projektdatei. Der Schnellstart **Projekt → Szene im
Browser testen (WebGPU Beta)** verwendet die gespeicherte Auswahl.
Ältere Projekte verwenden zunächst das Basisprofil.

Für einen Test über die Kommandozeile nach dem Bau des Editors in
`out/linux` den Befehl `python3 tools/web_export.py projects/WebOrbit` ausführen.
Bei einem anderen Build-Pfad die Option `--editor` verwenden.

### Windows

Vorausgesetzt werden Windows x64, Visual Studio 2022 mit C++ und
CMake/Ninja, Git, Python 3 mit py-Launcher und DXC mit SPIR-V-Unterstützung
im PATH oder unter `VULKAN_SDK/Bin`. Die normale Desktop-Konfiguration
benötigt weiterhin ihre bisherigen Abhängigkeiten. Alle folgenden Builds
nacheinander in einer x64 Developer PowerShell aus dem Repository starten.

```powershell
$env:_CL_ = '/MP1'
$env:CMAKE_BUILD_PARALLEL_LEVEL = '2'
$env:EMCC_CORES = '2'
$env:BINARYEN_CORES = '2'
./tools/setup_webgpu.ps1
cmake -G Ninja -S . -B out/desktop -DCMAKE_BUILD_TYPE=Release -DKROM_BUILD_WEBGPU=ON
cmake --build out/desktop --target krom_editor_vulkan krom_editor_dx11 webgpu_smoke webgpu_contract_quad -j2
cmake --build out/desktop --target krom_scripts_WebOrbit krom_scripts_WebBounce -j2
python tools/web_export.py projects/WebOrbit
python -m http.server 8080 --bind 127.0.0.1 --directory projects/WebOrbit/Build/Web
```

Danach [http://127.0.0.1:8080/](http://127.0.0.1:8080/) aufrufen.
Der CLI-Export sucht `out/desktop/bin/krom_editor_vulkan.exe`.
Bei einem anderen Build-Verzeichnis `--editor <Pfad-zur-Editor-EXE>`
angeben. Der Modus `--generate-bindings` führt denselben Generator wie
der Editor ohne Fenster aus. Der Editor verwendet Python aus dem lokalen
emsdk und startet den Web-Build in `out/web`. Der erste Build kann dauern.
`out/web` wird zwischen Projekten geteilt. Gleichzeitige Web-Exporte im
selben Quellbaum werden abgewiesen.

Das [Setup](../tools/setup_webgpu.ps1) legt die Toolchains nur in `out/`
ab. Es enthält die Bezugsadressen, Versionsstände und SHA-256-Prüfsummen
der Dawn-Archive. Getestete Kombination für diesen Quellbaum ist emsdk
7.0.5 mit Emdawnwebgpu und Tint aus Dawn v20261225.195847. Die native
VS-2022-Bibliothek und ihr Tint stammen aus v20260201.182244, da die
neuere Windows-Bibliothek eine neuere MSVC-Laufzeit benötigt.
`KROM_BUILD_WEBGPU` ist standardmäßig aus. Der normale Editor rendert
weiter mit Vulkan oder DX11. Der separate SDK-Editor bietet die beiden
Web-Aktionen noch nicht an.

## Was wird kompiliert?

Der Windows-Editor behält seine Hot-Reload-DLLs. Emscripten übersetzt
die .cpp- und .cxx-Dateien aus `Assets/Scripts` und `scripts` sowie
`generated/ScriptBindings.cpp` direkt ins Spiel. Alle Projekt-Skripte
müssen portabel sein, auch wenn sie in der gewählten Szene nicht aktiv
sind. Eine DLL oder eine nur für Windows gebaute Bibliothek kann der
Browser nicht laden. Vor dem Build werden die Szenenauswahl, Skriptklassen,
gespeicherten Felder und direkte Sprite-Verweise geprüft. Die Dateiliste
für das Datenpaket ist auf erlaubte Inhaltstypen im Standardordner
`Assets` begrenzt. Skriptordner, Quellcode, DLLs, PDBs und `generated`
werden nicht eingepackt. Ab der Szenenauswahl verfolgt der Export Dateiverweise
in Materialien, Prefabs, Modellen, Sprites und den erkannten Skripten.
Für zur Laufzeit zusammengesetzte Pfade zusätzliche Muster relativ zu
`Assets` in `web-assets.json` neben `krom-project.json` angeben, zum Beispiel
`["Audio/**/*.ogg", "Skins/*.png"]`. Die statische Suche kann beliebigen
C++-Code nicht auswerten. Vor der Veröffentlichung alle Spielpfade testen.

### Wiederholte Vorschau

Der Fortschritt umfasst Abhängigkeiten, Konfiguration, Programm, Beleuchtung,
Datenpakete und Veröffentlichung. Ninja prüft das Programm mit `-j2`.
Ein Szenenwechsel allein erfordert weder Kompilieren noch Linken.
Im Standardmodus enthält `project.data` Konfiguration und Szenen, `resources.data` die
benötigten Ressourcen einschließlich vorberechneter Umgebungsbeleuchtung.
Unter `out/web/packages` werden pro Pakettyp acht Versionen nach Inhalt
wiederverwendet. Die Vorschau verwendet nach Inhalt versionierte URLs
und SHA-256-ETags. Ressourcenpakete ab 8 MiB speichert Emscripten zusätzlich
in IndexedDB, soweit der Browser lokalen Speicher zulässt.
Nur vollständig unveränderte generierte Vorschauordner werden beim Wechsel
verworfen. Alte und manuell ergänzte Ausgaben bleiben erhalten.

## Unterstützter Umfang

* Eine WebGPU-Grafikqueue mit Canvas bzw. HWND, Tiefenpuffer, indizierten
  Dreiecken, Texturen, Alpha und additiver Mischung. Der Browser erhält
  vorübersetztes WGSL aus `shaders/web_forward.*.hlsl` über DXC und Tint.
  Die Bindungsgruppe 0 verwendet 0 für die Kamera, 16 für die Textur und
  40 für den Sampler. Das Manifest enthält Bindungen und Prüfsummen.
* Ein eigener einfacher Renderpfad verwendet KROMs ECS, Sprite-DrawList,
  Meshdaten und Kameramatrizen. Statische Dreiecksmeshes verwenden
  Basisfarbe, Basistextur, Rauheit, Metallanteil, Umgebungslicht und
  höchstens ein gerichtetes Licht. Die Geometrie wird auf der CPU
  transformiert und pro Frame übertragen. Für große Szenen ist das teuer.
* Eine Einzelthread-Laufzeit steuert die Frames über den Animationstakt
  des Browsers. Fence-Callbacks begrenzen die ausstehenden Frames.
  Der erste Touchkontakt wird als linke Maustaste angeboten. Weitere
  Kontakte liefert `engine::platform::ActiveTouches(ctx.GetInput())`
  aus `platform/ITouchInput.hpp` mit Pointer-ID und Pixelkoordinaten.
* Die KROM-Menüsteuerung verarbeitet UI-Eingaben. Das Web zeichnet
  `.kui`-Layouts, Verlaufsecken, Rahmen, Bilder und Glyphen sowie Text aus
  der Skript-API. Als Standardschrift dient die mitgelieferte DejaVu Sans
  2.37, falls `Assets/fonts/default.ttf` fehlt. Die Lizenz liegt bei.
  Farbverläufe werden pro Dreieck interpoliert. Die Wiedergabe komplexer
  UI-Layouts wurde nicht auf Gleichheit mit Desktop geprüft.
* Jolt 5.5 läuft in der Web-Laufzeit ohne Worker. miniaudio 0.11.26
  verwendet die Web-Audio-Ausgabe nach Benutzereingabe. Chrome meldet
  die veraltete ScriptProcessorNode-API. Getestet ist eine WAV-Datei.
  Für die Bibliotheken nutzt CMake dieselben FetchContent-Quellen wie der
  Desktop. `KROM_WEB_PHYSICS=OFF` und `KROM_WEB_AUDIO=OFF` schalten sie
  im Web-Build getrennt ab.
* Die Web-Ausgabe überspringt die umfangreichen Desktop-Renderpässe.
  Keine allgemeine Shader- oder Materialgraph-Konvertierung, kein
  GPU-Skinning, keine vollständige glTF-Abnahme, keine Offscreen-Pässe,
  kein MSAA, keine Schatten, kein IBL, Bloom, GTAO, SSR, GI, Forward+,
  Partikelsystem oder Hot Reload im laufenden Tab. Compute ist auf
  den direkten Dispatch mit einem Schreibpuffer an Binding 48 beschränkt.
  Einen Buffer kann das AddOn per Callback auslesen. Textur-Readback,
  indirekte Befehle und eine dedizierte Compute-Queue fehlen.
  Der Export erkennt nur einen Teil inkompatibler Inhalte. Ein erfolgreicher
  Build garantiert daher keine Übereinstimmung mit dem Desktop-Bild.

## Tests

```powershell
python tests/test_web_export.py
python tests/test_web_delivery.py
python tools/web_export.py projects/WebBounce
python tests/test_web_shaders.py
node tests/webgpu_browser.cjs projects/WebBounce/Build/Web index.html bounce
cmake --build out/desktop --target krom_editor_loading_tests krom_addon_tests krom_tests -j2
ctest --test-dir out/desktop --output-on-failure -j1
Push-Location out/desktop/bin
./webgpu_smoke.exe --test
./webgpu_contract_quad.exe --test
Pop-Location
# Frische Projektkopie verwenden, der Editor speichert beim Export.
Copy-Item -Recurse projects/WebOrbit out/OrbitQA
$project = (Resolve-Path out/OrbitQA/krom-project.json).Path
$job = Start-Process out/desktop/bin/krom_editor_loading_tests.exe -ArgumentList @('--web-export', ('"' + $project + '"')) -WindowStyle Hidden -PassThru
$job.WaitForExit()
if ($job.ExitCode) { throw 'Editor export failed' }
# Node, Playwright und installiertes Chrome erforderlich
node tests/webgpu_browser.cjs out/OrbitQA/Build/Web
cmake --build out/web --target webgpu_smoke webgpu_contract_quad sprite_2d_webgpu textured_cube_webgpu load_3d_model_webgpu -j2
node tests/webgpu_browser.cjs out/web/bin webgpu_contract_quad.html
```

Für den echten Vorschaujob `--web-preview` statt `--web-export` verwenden.
Der Browser-Test protokolliert den Adapter und prüft beim WebOrbit-Export
das Verhältnis der Drehgeschwindigkeiten, Touch-Emulation, Tastatur, Maus
und 20 Größenänderungen. Ein emulierter Kontakt ersetzt keinen Telefontest.

## Prüfung vom 26.12.2026

* Windows Release mit MSVC 2022, Ninja, jeweils höchstens zwei Build-Jobs
  und einem Compilerprozess pro Job. Die drei CTest-Suiten, Build-Tools,
  fünf Paketierungstests und acht HLSL-Quellen über DXC und Tint bestanden.
  Nur das Web-Shaderpaar ist als Rendering-Pipeline integriert. Die weiteren
  Quelltexte testen die Konvertierung. Die allgemeine ShaderRuntime und
  ihr Desktop-Cache sind noch nicht um WGSL-Zielprofile erweitert.
* Native Dawn-Proben für Dreieck und zwei Quads bestanden. Der Quad-Test
  prüft 21 Einreichungen mit wechselnder Größe und liest nach einem
  Compute-Dispatch die erwarteten vier Zahlen 2, 9, 20 und 35 zurück.
  Derselbe Test im Browser bestand. Ein fehlendes WebGPU erzeugte eine
  sichtbare Meldung. Die automatische Prüfung zählt keine GPU-Allokationen.
* Versteckter DX11-Editor mit WebBounce-Export und Vulkan-Editor mit
  WebOrbit-Vorschau bestanden. Vor dem Export wartet der Test fünf Frames
  ohne ausstehende Shader-Kompilierungen ab. Im Wrapper liefert
  `Krom::ShaderCompilesPending()` den Status, im Editor zusätzlich
  `GetShaderRuntime().GetShaderCompileProgress()`. Für einen Test ohne
  sichtbaren Browser `KROM_WEB_TEST_PREVIEW` auf den Pfad einer temporären
  URL-Datei setzen. Im normalen Editor muss die Variable entfernt sein.
  In der isolierten Testkopie ohne geladene Projekt-DLL protokolliert der
  Editor beim Laden eine vorläufig unbekannte Skriptklasse. Die Werte
  blieben beim Speichern erhalten und liefen in WebAssembly.
* Für WebOrbit wurden auch die Änderung von 90 auf 45 Grad pro Sekunde
  und ein umgekehrtes Vorzeichen im Skript getestet. Nur die Änderung des
  Inspector-Felds erforderte keine Neukompilierung. Der Web-Build prüft
  beim erneuten Konfigurieren die Skriptinhalte, damit das Wiederherstellen
  einer Datei mit älterem Zeitstempel keine neuere Objektdatei übernimmt.
* Chrome 159.0.8154.113, headless, Nvidia Turing, Softwareadapter false.
  Die Browserproben liefen unter Loopback-HTTP aus einem Unterverzeichnis.
  Geprüft wurden auch die Sprite-Demo, der texturierte Würfel und das
  statische Drachenmodell aus einer GLB-Datei. Der WebBounce-Test prüft
  Sprung und Bodenkollision, UI, Text, ein nicht stummes Web-Audio-Signal
  und den angezeigten Bestwert nach einem Reload.

Die folgenden Einzelmessungen bei 640 × 480 stammen aus dem Browser-Test
mit `KROM_PERF_WEB=1`. Er wartet nach Ausblenden des Ladehinweises 1,8 s
und misst 120 Abstände der Browser-Animationscallbacks. Die Werte enthalten
keine GPU-Zeiten. Der JS-Heap enthält nicht den gesamten Wasm- oder GPU-Speicher.
Die Ladedauer reicht vom Aufruf bis zum leeren Statustext. Die Bytezahl
betrifft die decodierten Subressourcen ohne HTML und Lizenztexte.

| Beispiel | Laden | Bytes | JS-Heap | Median | 95. Perzentil |
|---|---:|---:|---:|---:|---:|
| WebOrbit | 164 ms | 6.263.374 | 6,8 MB | 6,9 ms | 7,0 ms |
| WebBounce | 166 ms | 6.233.347 | 6,0 MB | 6,9 ms | 7,1 ms |
| Textured Cube | 587 ms | 6.162.053 | 4,3 MB | 6,9 ms | 7,0 ms |
| Load 3D Model | 616 ms | 14.007.775 | 12,2 MB | 6,9 ms | 7,0 ms |

Ausstehend bleiben Hardwaretests auf einem Telefon über HTTPS, weitere
Browser, reproduzierbar erzwungener Geräteverlust, eine vollständige
Shader- und Asset-Abhängigkeitsanalyse sowie automatisierte WebGPU-CI.
Für die Web-Ausgabe liegt kein belastbarer Bildfolgenvergleich auf
Gleichheit mit Vulkan und DX11 vor. Die anspruchsvollen Desktop-Pässe
sind in diesem Profil abgeschaltet. Es gibt keine Freigabe für
GI-Bildqualität oder eine allgemeine Leistungszusage.
