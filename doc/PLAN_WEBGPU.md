# WebGPU in KROM

Planungsstand 26.12.2026, Codebasis `f9f371c`. Die Aufgaben unten beschreiben
den ursprünglichen Zielumfang. Für die tatsächlich gebaute Beta gelten die
[Testanleitung und Funktionsgrenzen](WEBGPU.md) sowie der
[Bildvergleich der Desktop-Editoren](WEBGPU_REGRESSION.md).
Neue Datei-, Options- und Targetnamen sind Vorschläge. Die Häkchen erst nach der
jeweiligen Abnahme setzen und den getesteten Stand am Ende eintragen.

## Ziel und erste Entscheidungen

Ein Entwickler öffnet ein Projekt im Windows-Editor, wählt **Im Browser testen**
und spielt dieselbe Szene im Browser. **Web exportieren** erzeugt einen Ordner,
der sich auf einem statischen HTTPS-Server bereitstellen lässt. Spielcode bleibt C++.
Die erste Abnahme umfasst ein 2D-Projekt mit Touch und eine einfache texturierte
3D-Szene. Die unterstützten Funktionen werden beim Export geprüft.

- Ein AddOn `addons/webgpu` implementiert KROMs Renderer-Schnittstellen. Unter
  Windows nutzt es Dawn, im Browser Emscripten mit Emdawnwebgpu. Beide Builds
  teilen sich die Renderbefehle und WGSL-Shader. Plattformspezifisch bleiben
  insbesondere Start, Oberfläche und Ereignisverarbeitung.
  [C++ und CMake für beide Ziele](https://developer.chrome.com/docs/web-platform/webgpu/build-app).
- Zuerst ein kleines natives Beispiel, direkt danach dasselbe Beispiel im Browser.
  So testen wir die größte Plattformabweichung vor dem Ausbau des Renderers.
  Kein eigenes DX12- oder WebGL-Backend. Der Editor bleibt zunächst auf Vulkan/DX11.
- Auf der GTX 1660 meldet Chrome WebGPU über D3D12 als verfügbar. Die Karte ist
  das erste Testgerät. Die Basis muss ohne optionale Adapterfunktionen wie
  `shader-f16`, BC-Kompression und Zeitstempel funktionieren. Für ein Handy
  zählt ausschließlich ein Test auf dem Gerät.
- Beide bestehenden Renderer, die Voreinstellungen und der Null-Test bleiben
  erhalten. Bei ausgeschaltetem WebGPU darf der Build keine neuen Werkzeuge laden.

## Reihenfolge

| Paket | Ergebnis | Benötigt |
|---|---|---|
| 1 | Ein Dreieck aus demselben C++-Code unter Windows und in Chrome | – |
| 2 | Erprobter Weg von KROM-HLSL zu geladenem WGSL | 1 |
| 3 | Texturiertes Objekt über KROMs Geräte- und Befehls-Schnittstellen | 1, 2 |
| 4 | Browserfähige KROM-Laufzeit mit einem Frame pro Aufruf | 1, 3 |
| 5 | 2D und einfaches 3D mit echter Eingabe auf PC und Handy | 2–4 |
| 6 | Reproduzierbarer Projekt-Export per Kommandozeile und Editor | 5 |
| 7 | Beleuchtung, PBR und weitere Funktionen je nach Messung | 6 |

## Was beim Export mit den C++-Skripten passiert

| Einsatz | Wie das Projekt gebaut wird | Ergebnis |
|---|---|---|
| Windows-Editor, heute | `krom_add_project_script_module` baut die Skripte und den Moduleinstieg als austauschbare Bibliothek. | `krom_scripts_<Projekt>.dll` für Hot Reload |
| Windows-Spiel, heute | `krom_add_project_runtime` bindet über `krom_link_project_scripts` die Projektquellen direkt ins Spiel ein. | Spiel-EXE mit Skriptcode |
| Browser-Spiel, geplant | Emscripten übersetzt dieselben portablen Quellen und die generierte Registrierung für WebAssembly. | `krom.wasm` mit Engine und Skriptcode |

Der Editor behält den Ablauf aus [ScriptHotReload.md](ScriptHotReload.md).
Für die erste Web-Vorschau wird nach einer Codeänderung inkrementell gebaut,
neu gelinkt und die Seite nach erfolgreichem Build neu geladen. Dabei startet
die Szene von vorn. Eine Änderung nur an einem gespeicherten Inspector-Wert
soll das Datenpaket aktualisieren, ohne die Skripte neu zu kompilieren.

**Früher Test in Paket 4, verbindlich für Paket 6**

1. Eigenes kleines Testprojekt mit `Rotate.hpp` und `Rotate.cpp` aus
   `projects/DemoProject/Assets/Scripts/Wuerfel/` anlegen. Die aktuelle
   CMake-Funktion sammelt alle Projektquellen, auch Skripte anderer Szenen.
   So bleibt der Test unabhängig von den übrigen Demo-Abhängigkeiten.
2. Vor dem Konfigurieren des Web-Builds die Skriptregistrierung über
   `GenerateCppScriptBindings` aus `addons/editor/EditorScriptAssets.cpp`
   auf dem Host aktualisieren. Für CLI und Editor denselben Generator nutzen.
   Bei vorhandenen Skripten und fehlender oder veralteter
   `generated/ScriptBindings.cpp` den Export mit Diagnose stoppen.
3. Für das Wasm-Ziel `krom_link_project_scripts` aufrufen. Skripte aus
   `Assets/Scripts/` und `scripts/` einschließen. `KROM_HAS_GAME_SCRIPTS`
   dem Projekteinstieg zuordnen. In Anlehnung an `examples/editor_scene_runtime.cpp`
   nach dem Laden des Projekts und vor dem Erzeugen der Szene genau einmal
   `KromRegisterGameScripts(Krom::GetScriptRegistry())` aufrufen.
   Keine doppelte Registrierung über den Wrapper. Den absoluten Windows-Pfad
   aus `KROM_DEFAULT_PROJECT_FILE` durch einen virtuellen Projektpfad ersetzen.
4. Im Inspector `speedDegPerSecond` auf 90 setzen. Nach einer Sekunde
   simulierter Zeit muss das Objekt um 90 Grad gedreht sein. Dann nur den
   Feldwert auf 45 ändern und erneut prüfen. Anschließend die Drehrichtung
   im Testskript umkehren und einen neuen Web-Build prüfen. Die Tests müssen
   ohne Projekt-DLL funktionieren, auch mit geschlossenem Editor.
5. Skripte mit Win32-Aufrufen oder Abhängigkeiten, die nur als Windows-DLL
   vorliegen, brauchen eine portable Implementierung oder eine für Wasm
   gebaute Bibliothek. Betroffene Datei und Abhängigkeit im Build-Log nennen.
   Quellcode, DLLs, PDBs und `generated/` aus dem Release-Datenpaket ausschließen.
   Ein Skript darf beim Export nicht unbemerkt entfallen.

## Arbeitspakete

### 1 · Zweifacher Build und erster Browser-Frame

- [ ] In `CMakeLists.txt` die Option `KROM_BUILD_WEBGPU` mit Standardwert
  `OFF` ergänzen. In `cmake/KromWebGPU.cmake` die getesteten Versionen von
  Dawn, Emdawnwebgpu und emsdk sowie Bezugsquelle, Lizenz und Prüfsumme festhalten.
  Das [Emdawnwebgpu-Paket](https://dawn.googlesource.com/dawn/+/refs/heads/main/src/emdawnwebgpu/pkg/README.md)
  und native Header auf zueinander passende Versionen festlegen.
- [ ] Zwei getrennte Build-Verzeichnisse vorsehen. Der Windows-Build erzeugt
  native Programme und Shader-Werkzeuge. Ein mit `emcmake` konfigurierter
  Build erzeugt ausschließlich Wasm-Ziele. Für den ersten Test vor dem Einbinden
  der Desktop-Targets einen schmalen CMake-Pfad anbieten. `KROM_MINIMAL`
  bleibt dem Null-Test vorbehalten.
- [ ] `examples/webgpu_smoke.cpp` mit einem kleinen WGSL-Testshader anlegen.
  Adapter und Gerät asynchron anfordern, Fehler und Geräteverlust protokollieren,
  verfügbare und tatsächlich aktivierte Limits und Features ausgeben. Unter
  Windows ein HWND verwenden, im Web ein Canvas. Format aus den Fähigkeiten
  auswählen. Native Präsentation und Übergabe an den Browser getrennt behandeln.
- [ ] Das Target `webgpu_smoke` in beiden Builds ausführen. Im Browser über
  localhost starten, fehlendes WebGPU, abgelehnte Geräteanfrage und fehlende
  Dateien sichtbar melden. Keine experimentellen Browserflags voraussetzen.

**Vorgesehene Testbefehle nach Umsetzung von Paket 1** im Windows-Entwicklerterminal
mit aktiviertem emsdk, Python 3, CMake und Ninja. Das Web-Target soll seine Dateien unter
`out/web/bin` ablegen. Die Befehle setzen die neuen Targets voraus.

```powershell
$env:CMAKE_BUILD_PARALLEL_LEVEL = '2'
$env:EMCC_CORES = '2'
$env:_CL_ = '/MP1'
cmake -S . -B out/webgpu-win -G Ninja -DCMAKE_BUILD_TYPE=Release -DKROM_BUILD_WEBGPU=ON -DKROM_BUILD_EDITOR=OFF
cmake --build out/webgpu-win --target webgpu_smoke -j2
& .\out\webgpu-win\bin\webgpu_smoke.exe

emcmake cmake -S . -B out/web -G Ninja -DCMAKE_BUILD_TYPE=Release -DKROM_BUILD_WEBGPU=ON -DKROM_BUILD_EDITOR=OFF -DKROM_BUILD_VULKAN=OFF -DKROM_USE_GLFW=OFF
cmake --build out/web --target webgpu_smoke -j2
python -m http.server 8080 --bind 127.0.0.1 --directory out/web/bin
```

Auf diesem Rechner immer nur einen Build gleichzeitig ausführen, auch bei
unterschiedlichen Build-Verzeichnissen. Für jeden Build gilt maximal `-j2`.
In Chrome `http://127.0.0.1:8080/webgpu_smoke.html` öffnen. Das Testziel
braucht weder Jolt noch miniaudio. Beide Abhängigkeiten für diesen Pfad auslassen.

**Abnahme** — Das farbige Dreieck erscheint in beiden Builds, reagiert auf
Größenänderungen und bleibt nach Minimieren oder Tabwechsel sichtbar. Bei
0 × 0 Pixeln pausiert die Ausgabe. Kein Validierungsfehler. Ein absichtlich
abgelehnter Adapter erzeugt eine lesbare Meldung. Dieser Test darf direkt
WebGPU aufrufen und gilt noch nicht als KROM-Renderer.

### 2 · Shader-Konvertierung vor dem Ausbau beweisen

In `include/assets/AssetRegistry.hpp` gibt es bereits `ShaderSourceLanguage::WGSL`.
Ein passendes Zielprofil und ein Ladeweg für Web-Artefakte fehlen.

- [ ] `ShaderTargetProfile::WebGPU_WGSL` und `ShaderTargetApi::WebGPU` hinten
  ergänzen. WGSL als `ShaderBinaryFormat::SourceText` mit explizitem Zielprofil
  ablegen. `ShaderCompiler.cpp`, `ShaderCompilerShared.cpp` und
  `ShaderRuntimeAssets.cpp` auf Profilwahl, Cache-Schlüssel und Ladeweg prüfen.
- [ ] Ein natives Werkzeug `krom_web_shaders` erprobt HLSL → DXC → SPIR-V →
  [Tint](https://dawn.googlesource.com/dawn/) → WGSL. Testkorpus aus
  `shaders/quad_unlit.vs.hlsl`, `quad_unlit.ps.hlsl`, `fullscreen.vs.hlsl`,
  `passthrough.ps.hlsl` sowie den eingebetteten HLSL-Quellen aus
  `addons/sprite2d/SpriteRenderer.cpp` bilden. Eingebettete Quellen für das
  Werkzeug zugänglich machen, ohne eine zweite Kopie zu pflegen.
- [ ] Die DXC-Option `-fvk-use-dx-layout`, Registerverschiebungen aus
  `ShaderCompilerDXC.cpp` und explizite Bindings aus `shaders/krom_platform.hlsl`
  gesondert testen. HLSL-Slots für Konstanten, Texturen, Speicherpuffer, Sampler
  und Schreibzugriffe eindeutig auf WGSL-Gruppen und Bindings abbilden.
  Nur tatsächlich benötigte Einträge pro Pipeline belegen. CPU-Offsets,
  Matrixorientierung, Array-Abstände und dynamische Buffer-Offsets prüfen.
- [ ] Pro Variante WGSL, Einstiegspunkt, Stufe, Bindungstypen, Layout-Hash,
  Quell- und Include-Hashes, Defines und Werkzeugversionen ins Manifest schreiben.
  Paket bei Änderungen reproduzierbar neu erzeugen. Das Web lädt fertiges WGSL.
  Die GPU-Pipeline entsteht weiterhin im Browser.

**Abnahme** — Die Shaderpaare bilden auf beiden Zielen gültige Pipelines.
Ein kleines Testbild mit asymmetrischer Textur, Transformation und Alpha erkennt
vertauschte UVs, Farbkanäle und fehlerhafte Konstanten. Ein fehlerhaftes Binding
muss den Test mit Shadername und Variante scheitern lassen.

**Entscheidung bei Fehlschlag** — Zuerst Web-spezifische DXC-Optionen und
ein explizites Layout für den betroffenen Fall testen. Falls Tint den kleinen
Korpus nicht zuverlässig verarbeitet, für die ersten Testpässe begrenzte
WGSL-Varianten zulassen und die betroffenen Shader dokumentieren. Die bestehenden
Vulkan-Flags bleiben unverändert. Material-Graph und beliebige Projektshader erst
nach einer eigenen Abnahme freigeben.

### 3 · WebGPU als KROM-AddOn

- [ ] `addons/webgpu/CMakeLists.txt` mit Target `engine_webgpu` anlegen.
  `WebGPUDevice`, `WebGPUCommandList`, `WebGPUSwapchain` und `WebGPUFence`
  implementieren. Dawn-Header bleiben im AddOn. `DeviceFactory::BackendType`,
  `src/renderer/DeviceFactory.cpp`, `include/krom.h`, `src/app/KromWrapper.cpp`
  und `examples/ExampleBackend.hpp` um WebGPU erweitern. Bestehende Zahlenwerte
  beibehalten. Registrierung über `krom_link_self_registering_addon` auch mit
  Wasm-Linker und Release-Optimierung testen.
- [ ] Mit einer Grafik-Queue beginnen. Buffer, Texturen, Sampler, Uploads,
  Renderziele, Tiefentest, Pipeline- und Bind-Group-Layouts, Viewport, Scissor,
  Alpha-Blending und `DrawIndexed` umsetzen. Layouts aus dem Shadervertrag
  ableiten. Ressourcenwechsel an Passgrenzen auf verbotene gleichzeitige
  Lese- und Schreibzugriffe prüfen. Push-Konstanten bei Bedarf über einen
  ausgerichteten Uniform-Puffer abbilden.
- [ ] Den tatsächlich verfügbaren Umfang über `IDevice` melden. Compute,
  indirekte Befehle und weitere Formate erst nach Tests aktivieren.
  Nicht unterstützte Aufrufe mit Diagnose ablehnen. Kein lautloser Erfolg.
  Beim Resize alte Views freigeben und erst bei gültiger Größe neu anlegen.
- [ ] `webgpu_contract_quad` über `DeviceFactory`, `IDevice`, `ICommandList`
  und `ISwapchain` zeichnen. Bis Paket 4 übernimmt der kleine Test aus Paket 1
  die Fenster- und Canvas-Anbindung. Die WebGPU-Aufrufe wandern ins AddOn.

**Abnahme** — Unter Windows und im Browser zeigen zwei überlappende Quads
korrekte Tiefe, Textur, Transparenz und Farbraum. Nach 20 Größenwechseln gibt
es keine wachsende Anzahl lebender Zieltexturen. Ein Geräteverlust stoppt die
Ausgabe kontrolliert und bietet einen Neustart an.

### 4 · Browser-Laufzeit und nicht blockierende Frames

- [ ] `src/platform/web/` für `IPlatform`, `IWindow`, `IInput`, Timing und
  Dateizugriff ergänzen. `NativeWindowBackend::WebCanvas` in
  `include/platform/IWindow.hpp` hinzufügen. CSS-Größe, Pixeldichte und
  tatsächliche Renderauflösung getrennt führen. Die Canvas-Kennung muss bis
  zum Abbau der Oberfläche gültig bleiben.
- [ ] Den synchronen Start von `Krom::Graphics` und `IDevice::Initialize`
  berücksichtigen. Der Web-Einstieg fordert das Gerät vor dem Aufruf des
  Spieleinstiegs asynchron an. Das AddOn übernimmt das fertige Gerät genau
  einmal. Das Startprofil vor `RegisterEngineFeatures` festlegen, da die
  Registrierung in `EnsureInitialized` vor der Renderer-Initialisierung erfolgt.
- [ ] Den Inhalt der Schleife in `Krom::Run` in Start, einen Frame und
  Shutdown aufteilen. Desktop behält die Schleife. Im Web ruft
  [Emscripten](https://emscripten.org/docs/porting/emscripten-runtime-environment.html)
  pro Animationstakt einen Frame auf. Zustand und Callback-Daten müssen das
  Ende von `main` überleben. In `examples/editor_scene_runtime.cpp` den
  bisherigen sofortigen Shutdown nach Rückkehr aus `Run` für Web anpassen.
- [ ] GPU-Abschlüsse per Callback mit fortlaufenden Einreichungsnummern
  verfolgen. In `GpuResourceRuntime.cpp` und `FrameExecutionStage.cpp`
  alle blockierenden Fence-Wartepunkte prüfen. Belegte Frame-Slots vor dem
  Überschreiben erkennen und den nächsten Takt abwarten. Bei Upload-Engpässen
  Arbeit verschieben. Auch bei Shutdown und Readback keine Warteschleife auf
  dem Browser-Hauptthread. Ressourcen erst nach dem tatsächlichen Abschluss
  wiederverwenden.
- [ ] Zunächst ohne Pthreads bauen. `JobSystem::Initialize(0)` wählt heute
  automatisch Worker aus. Deshalb einen expliziten Modus für direkte Ausführung
  in `src/jobs/JobSystem.cpp` vorsehen. Weitere Threadstarts und Annahmen über
  Dateisystem, DLLs, Debug-Sanitizer und Toolprozesse beim Wasm-Build prüfen.

**Abnahme** — Mit künstlich verzögerten GPU-Abschlüssen bleibt die Seite
bedienbar. Nach Tabwechsel gibt es keinen Zeitsprung in der Simulation.
Beenden, Neustart und Geräteverlust lösen keine verspäteten Zugriffe aus.
Auf Windows laufen die bisherigen Beispiele und Tests unverändert.

### 5 · Erste spielbare KROM-Szenen

- [ ] In `src/app/KromEngineSetup.cpp` ein begrenztes Startprofil für beide
  WebGPU-Ziele ergänzen. Nur benötigte Pässe registrieren, einschließlich
  des Ausgabe-Passes bei gesetztem Asset-Pfad. Bloom, Forward+, GI, SSR,
  GTAO, Schatten und MSAA anfangs weglassen. Nach dem Laden der
  Projekteinstellungen das Profil erneut prüfen und Abweichungen melden.
- [ ] `examples/sprite_2d.cpp` als ersten Wrapper-Test nutzen. SpriteBatch,
  Animation, Alpha, additive Mischung, Kollision, Sortierung und die drei
  Skalierungsmodi prüfen. Für 3D einen kleinen unbeleuchteten Würfel mit
  Tiefentest ergänzen. `examples/textured_cube.cpp` verwendet bereits
  `Krom::SetPBR` und folgt deshalb erst in Paket 7.
- [ ] Maus, Tastatur und Touch mit stabilen Kontakt-IDs, Abbruch und
  Fokusverlust implementieren. Canvas-Koordinaten durch die virtuelle Kamera
  umrechnen. Eine kleine Testszene mit zwei gleichzeitig bedienbaren Flächen
  im Hoch- und Querformat testen. Doppelte Mausereignisse nach Touch vermeiden.

**Abnahme** — Die 2D-Demo erreicht die vorhandene Meldung über 100
Animationsrunden. Der Würfel dreht sich ohne fehlende Seiten oder falsche
Tiefenreihenfolge. Beide laufen in Chrome auf der GTX 1660 und auf mindestens
einem WebGPU-fähigen Telefon über HTTPS. Gerät und Browser festhalten.
Eine fehlende Geräteprüfung bleibt ausdrücklich offen.

### 6 · Vom Editor zum auslieferbaren Ordner

- [ ] Zuerst einen reproduzierbaren Kommandozeilenexport mit einem kleinen
  Testprojekt herstellen. In `cmake/KromProjectTargets.cmake` den Web-Wrapper
  ergänzen und `krom_link_project_scripts` für statisch eingebundene
  C++-Skripte nutzen. Die Wasm-Runtime separat bauen. Keine Desktop-Bibliotheken,
  Editor-Module oder Windows-Shaderwerkzeuge ins Web-Paket kopieren.
- [ ] Szenen, Skriptvarianten, Materialien, Texturen, Schriften und benötigte
  Engine-Shader erfassen. Für zur Laufzeit erzeugte Materialien eine explizite
  Variantenliste vorsehen. Der Desktop-Warm-up in `ExportProjectBuild` allein
  deckt sie nicht ab. Bekannte Lücken vor Export melden, unerwartete fehlende
  Varianten im Browser mit Name und Schlüssel anzeigen.
- [ ] Über [Emscripten Preloading](https://emscripten.org/docs/porting/files/packaging_files.html)
  nur benötigte Dateien mit stabilen virtuellen Pfaden einbinden. Ausgabe in
  einen separaten Ordner mit `index.html`, `krom.js`, `krom.wasm`, `krom.data`,
  Manifest und Lizenzhinweisen. Ladefortschritt und Fehler anzeigen.
  HTTP-Server mit korrektem Wasm-MIME-Typ und relativen Pfaden testen.
- [ ] Erst dann `app/KromEditorApp.cpp` um **Im Browser testen** und
  **Web exportieren** ergänzen. Werkzeuge prüfen, Build-Log anzeigen, lokalen
  Testserver nur an Loopback binden und wieder beenden. Für das Telefon eine
  [sichere HTTPS-Testadresse](https://developer.mozilla.org/en-US/docs/Web/API/WebGPU_API)
  vorsehen. Die normale HTTP-LAN-Adresse des PCs reicht dafür nicht zuverlässig.
  SDK-Paketierung und DE/EN-Texte gesondert prüfen.

**Abnahme** — Ein frischer Export startet aus einem Unterordner ohne Quellbaum,
lokalen Shader-Cache oder installierte Entwicklertools auf dem Spielgerät.
Ein statisch eingebundenes C++-Skript reagiert auf Berührung. Ein fehlendes
Asset und eine unbekannte Shader-Variante liefern verständliche Fehler.
Ein abgebrochener Export erhält die letzte funktionierende Ausgabe.

### 7 · Ausbau nach dem ersten Export

1. Audio nach Nutzerinteraktion, persistente Spielstände, UI, Text und
   Jolt getrennt aktivieren. Dann ein vollständiges kleines Spiel abnehmen.
2. PBR mit `textured_cube.cpp`, glTF mit `load_3d_model.cpp`, danach
   Material-Graph, Animation, Schatten und IBL einzeln freischalten.
3. Compute mit einem überprüfbaren Pufferergebnis testen. Danach Partikel,
   Forward+, GTAO, SSR und GI je nach Limits und Bildqualität bewerten.
   Für jede Erweiterung Shaderabdeckung, Speicherbedarf und Gerätetests festhalten.

**Abnahme je Erweiterung** — Eine exportierte Referenzszene nutzt die Funktion.
Eine zweite Prüfung mit deaktivierter Funktion zeigt, dass der bisherige
Funktionsumfang erhalten bleibt. Bei fehlender Geräteunterstützung greift
die dokumentierte Ersatzdarstellung oder der Export meldet die Voraussetzung.

## Regressionen und Freigabe

- In `.github/workflows/build.yml` bestehende Jobs beibehalten. Separat
  WebGPU nativ und Wasm bauen, Shader-Testkorpus prüfen und einen Browserstart
  automatisieren. Einen Softwareadapter im Log markieren. Fehlende Hardware
  ergibt keine bestandene Hardwareprüfung.
- Pro Änderung an gemeinsamen Pfaden `addon_boundaries`, `addon_contracts`
  und `engine_suites` in den passenden Builds ausführen. Vorher und nachher
  Vulkan und DX11 bei identischer Szene, Kamera, Auflösung, Belichtung,
  Zeitschritt und Qualität aufnehmen. Für WebGPU denselben unterstützten
  Funktionsumfang vergleichen. Abweichende Einstellungen protokollieren.
- Je eine Bildfolge mit ruhender Kamera, langsamer Fahrt, nach dem Anhalten
  und mit bewegten Objekten auswerten. Bei aktiver GI zusätzlich große
  gleichmäßige Wände und Böden prüfen, auch auf den bisherigen Backends.
  Wandernde Flecken, Flimmern, Helligkeitssprünge und instabile Reflexionen
  gegenüber der Ausgangsaufnahme benennen. Betroffene Optimierungen bis zur
  Behebung deaktiviert lassen. Einzelbilder und FPS allein reichen nicht.
- Ladezeit, Downloadgröße, Speicherbedarf und Framezeiten (Median und 95.
  Perzentil) nach gleicher Aufwärmphase messen. GPU-Zeiten nur bei verfügbarer
  Zeitstempelabfrage ausweisen. Erst danach Leistungsziele je Geräteklasse setzen.

## Arbeitsprotokoll

| Stand | Geprüft | Offen |
|---|---|---|
| `f9f371c` · Planung | Schnittstellen, Build, Export und Chrome-Bericht gesichtet | Pakete 1–7, alle Builds, Geräte- und Bildfolgenprüfungen. Vorhandene Bildartefakte noch nicht erhoben. |
| `ca721e4` und `37bd179` · erste Integration | Native und Browser-Tests, texturierte Geometrie, Sprite-Animation, WebOrbit mit statischen C++-Skripten, Export über Editor und CLI | WebGPU hat ein eigenes reduziertes Profil. Allgemeine Materialkonvertierung und Test auf einem echten Telefon stehen aus. |
| WebBounce · Ausbau | Jolt, UI, Text, Klickton, Spielstand nach Neuladen und Eingabe in Chrome geprüft. Wiederholung des Desktop-Vergleichs nach abgeschlossener Shaderkompilierung. | Fortgeschrittene Desktop-Pässe, komplexe Projekte, Gerätevergleich und Freigabe über die Windows-Testumgebung hinaus bleiben offen. |
