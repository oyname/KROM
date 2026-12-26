# WebGPU in KROM – Testversion für Windows und Chrome

## WebOrbit testen

Im Windows-Editor aus dem Quellbaum das Projekt
[WebOrbit](../projects/WebOrbit/krom-project.json) öffnen. Unter **Datei**
die Aktion **Szene im Browser testen (WebGPU Beta)** wählen. Der Editor
speichert die Szene, aktualisiert die C++-Registrierung, baut das Spiel in
`Build/WebPreview` und öffnet den Standardbrowser. Der lokale Server
lauscht auf einem freien Port von `127.0.0.1` und endet nach zehn Minuten
ohne Anfrage. Bei einem Fehler das Build-Protokoll lesen.

Orange dreht sich mit 90 Grad pro Sekunde, Mint mit −45. Beide Werte sind
im Inspector des jeweiligen Objekts unter **Rotate** gespeichert. Der
C++-Standardwert ist 50. Ein Klick, Tippen oder die Leertaste hält die
Bewegung an und setzt sie wieder fort. Bei zwei gleichzeitig gehaltenen
Fingern laufen beide Markierungen rückwärts. Für einen eigenen Test bei Amber
`speedDegPerSecond` auf 45 stellen und erneut die Vorschau starten.
Die Szene beginnt bei jedem Aufruf von vorn.

**Web exportieren (WebGPU Beta)** erzeugt `Build/Web` mit `index.html`,
`krom.js`, `krom.wasm`, `krom.data`, `manifest.json` und `licenses/`.
Den vollständigen Ordner auf einen statischen HTTPS-Server kopieren. Der
Server muss Wasm als `application/wasm` ausliefern. Lokale Dateilinks
funktionieren nicht. Für ein Handy eine HTTPS-Adresse mit gültigem
Zertifikat verwenden. Die Loopback-Vorschau ist nur auf dem PC erreichbar.
Ein vorhandener Export wird vor dem Austausch mit Zeitstempel gesichert.
Ältere Sicherungen belegen zusätzlichen Platz.

## Werkzeuge einrichten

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
werden nicht eingepackt. Auch ungenutzte Bilder und andere zugelassene
Assets können enthalten sein. Vor dem Veröffentlichen das Projekt prüfen.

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
* Die Web-Ausgabe überspringt die umfangreichen Desktop-Renderpässe.
  Keine allgemeine Shader- oder Materialgraph-Konvertierung, kein
  GPU-Skinning, keine vollständige glTF-Abnahme, keine Offscreen-Pässe,
  kein MSAA, keine Schatten, kein IBL, Bloom, GTAO, SSR, GI, Forward+,
  Compute, Partikelsystem oder GPU-Readback. UI und Text werden in
  diesem Pass nicht gezeichnet. Audio, Jolt, persistente Spielstände
  und Hot Reload im laufenden Tab sind nicht implementiert.
  Der Export erkennt nur einen Teil inkompatibler Inhalte. Ein erfolgreicher
  Build garantiert daher keine Übereinstimmung mit dem Desktop-Bild.

## Tests

```powershell
python tests/test_web_export.py
cmake --build out/desktop --target krom_editor_loading_tests krom_addon_tests krom_tests -j2
ctest --test-dir out/desktop --output-on-failure -j1
Push-Location out/desktop/bin
./webgpu_smoke.exe --test
./webgpu_contract_quad.exe --test
Pop-Location
# Frische Projektkopie verwenden, der Editor speichert beim Export.
Copy-Item -Recurse projects/WebOrbit out/OrbitQA
./out/desktop/bin/krom_editor_loading_tests.exe --web-export (Resolve-Path out/OrbitQA/krom-project.json)
# Node, Playwright und installiertes Chrome erforderlich
node tests/webgpu_browser.cjs out/OrbitQA/Build/Web
cmake --build out/web --target webgpu_smoke webgpu_contract_quad sprite_2d_webgpu textured_cube_webgpu -j2
node tests/webgpu_browser.cjs out/web/bin webgpu_contract_quad.html
```

Für den echten Vorschaujob `--web-preview` statt `--web-export` verwenden.
Der Browser-Test protokolliert den Adapter und prüft beim WebOrbit-Export
das Verhältnis der Drehgeschwindigkeiten, Touch-Emulation, Tastatur, Maus
und 20 Größenänderungen. Ein emulierter Kontakt ersetzt keinen Telefontest.
