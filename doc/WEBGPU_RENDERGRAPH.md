# Web-Renderer und WebGPU

Ausgangspunkt ist GitHub `origin/main` bei `34a6bead58e55d1c6fd1c1c7c9f2f7392e258331`. Der Branch heißt `feat/webgpu-rendergraph`.

## Architektur

Bisher rief der Wrapper `DrawScene` auf. Dieser Einstieg verwaltete Frame, Fence, Swapchain, ECS-Abfragen und Submit selbst. Quality zeichnete die 3D-Szene mit einem zweiten Encoder. Statische Daten hielten die Ressourcen über den Lebenszyklus einer Szene hinaus. Die generische CommandList erstellte für jeden Draw eine View und eine Bind Group.

Der Wrapper registriert jetzt `WebFeature` vor der Initialisierung. Die Plattform behält die asynchrone Initialisierung, die Browser-Schleife, das nicht blockierende Acquire und die Galerie-Hooks. Alle Profile verwenden denselben Aufruf von `RenderSystem::RenderFrame`. `RenderFrameOrchestrator` führt die registrierte Extraktion aus. `FrameGraphStage` baut und kompiliert den Graph bei einer Strukturänderung und löst seine Ressourcen je Frame auf. `FrameExecutionStage` zeichnet den `CompiledFrame` auf und übernimmt Submit, Fence und Present. Die Callbacks eines gecachten Graphen greifen auf die aktuellen Daten der Pipeline zu.

| Datei oder Verzeichnis | Aufgabe |
| --- | --- |
| `src/app/KromWrapper.cpp` | Registrierung, Zugriff auf die Lebenszeit des Spiels und Browser-Scheduling |
| `src/app/KromSceneManager.{hpp,cpp}` | Pfad des Environment-Assets und Revision beim Laden. Exposure kommt aus den vorhandenen Tonemap-Einstellungen. |
| `cmake/KromWebRuntime.cmake`, `addons/web_renderer/CMakeLists.txt` | Eigenes Target für die Pipeline und separates Testprogramm |
| `addons/web_renderer/Scene.{hpp,cpp}` | Aus dem Backend verschobene Extraktion, Registrierungslogik, Basic, Sprites, UI und Text |
| `addons/web_renderer/Quality.{hpp,cpp}` | Aus dem Backend verschobene Quality-Pipeline, Beleuchtung und GI-Historie |
| `addons/webgpu/Native.hpp`, `Device.cpp` | Gerätegebundener Cache, registrierte native Ressourcen, Zugriff auf den laufenden Encoder, Bindings und indirekte Kommandos |
| `addons/webgpu/Context.{hpp,cpp}` | Geräte-, Fehler- und Surface-Zustände sowie Generation asynchroner Aufrufe |
| `examples/webgpu_contract_quad.cpp` | Zusätzlicher Compute- und Readback-Test |
| `tests/test_webgpu_architecture.py`, `tests/webgpu_rendergraph.cjs`, `tests/webgpu_room.cpp` | Architektur, Browser-Vergleich und GI-Szene |

## Ressourcen und Passes

* Basic schreibt direkt ins Canvas. Sprites und UI laden die Farbe der Szene. Die Reihenfolge folgt aus den Schreibzugriffen auf denselben Backbuffer. Der Present-Zugriff markiert die Ausgabe.
* Quality erzeugt Schattenatlas, Tiefe, vier G-Buffer-Texturen, HDR und Reflexionsziele über den transienten Pool. Die Lebenszeiten ergeben sich aus den deklarierten Zugriffen. Die bestehenden Culling- und Aliasing-Regeln gelten unverändert.
* Bei aktiver GI sind Streuung, Cache-Aktualisierung, fünf Schritte der Lichtausbreitung, Fernfeld und Gather abhängig von den Szenendaten im Graph sichtbar. Die fünf Schritte verwenden logische Versionen zweier alternierender Buffer. Die beiden History-Paare wechseln nur bei einer Aktualisierung. Bei Wiederverwendung importiert die Pipeline die konvergierten Texturen direkt.
* Beleuchtung liest Schatten, Oberflächen, BVH und Probes. Optionale SSR- und Belichtungspasses liefern Daten für die AgX-Komposition. Die Shader einschließlich der Matrix-, Farb- und Binding-Konventionen bleiben unverändert.
* Der RenderGraph hat keine eigene öffentliche Importfunktion für Buffer. Die Pipeline verwendet `ImportRenderTarget` mit dem passenden Ressourcen-Typ und `SetResourceBinding` für den Buffer-Handle. Die Lesezugriffe heißen im Builder auch für SRV-Buffer `ReadTexture`.
* Die native WGSL-Pipeline nutzt die öffentliche CommandList als Eigentümer des Encoders. Die privaten WebGPU-Funktionen in `Native.hpp` lösen Textur-Handles auf und leihen den Encoder für Dawn-Passes aus. Die Standard-Forward-Pipeline benötigt andere Shader, Ressourcenlayouts und Feature-Beiträge. Wiederverwendet werden unter anderem der ShadowViewBuilder, die Szenen-BVH, IBL-Daten, Mesh-, Sprite-, UI- und Textfunktionen.

## Backend und Grenzen

Pro Gerät sind maximal 512 Bind Groups gespeichert. Bei automatischen Layouts identifiziert die Pipeline das exklusive Layout der Gruppe 0. Der Cache vergleicht Binding, Buffer, statischen Bereich, Texture View und Sampler und hält die Identitäten bis zur Invalidierung am Leben. Der Hash allein entscheidet nie über einen Treffer. Der View-Cache speichert die vollständige Standardansicht je persistentem Handle. Canvas-Views leben nur bis Present. Spezielle Ansichten einzelner Mips beim Asset-Upload bleiben lokal.

Die CommandList verwendet für Gruppe 0 die Bereiche b0 ab 0, t0 ab 16, s0 ab 40 und u0 ab 48. Ein Pipeline-Wechsel setzt die Bindings zurück. Uniform-Bereiche werden gegen das Geräte-Alignment geprüft. Die automatischen WGSL-Layouts verwenden statische Offsets. Echte dynamische Offsets erfordern explizite Layouts. Die erweiterte Unterstützung gilt für 2D-Texturen und Arrays mit einem Sample. Storage-Texturen sind auf RGBA8 UNORM und RGBA16 FLOAT mit einem Mip begrenzt. Indirektes Zeichnen wird nur bei aktiviertem IndirectFirstInstance gemeldet.

Der globale Context dient weiterhin dem asynchronen Start eines Geräts pro WebAssembly-Modul. Mehrere gleichzeitig aktive Geräte sind nicht vorgesehen. Bei Shutdown werden ausstehende Callbacks durch eine Generation entwertet. Ein Surface-Timeout überspringt einen Frame, Outdated konfiguriert die Surface neu. Ein Validierungsfehler wird protokolliert. Geräteverlust und Speichermangel stoppen weitere Frames. Ein Neustart nach Geräteverlust erfolgt über die bestehende Browser-Oberfläche.

Die Graph-Deklarationen betreffen die Pass-Kommunikation. Die einzelnen Mesh-, Objekt- und Materialbindungen der Quality-Geometrie bleiben innerhalb der Draws. Die einmalige BRDF-Integration, Material-Mips beim Upload und der optionale BVH-Diagnose-Readback haben eigene Submissions. Die 384-MiB-Schätzung enthält nun auch Schattenatlas und GI-Texturen. Sie ist keine Obergrenze für den gesamten Gerätespeicher mit gepoolten Zielen mehrerer Frames, Meshes und Materialien. Das Profil wird beim Start gewählt. Der automatische Budget-Fallback verwirft die GI-Historie.

## Reproduktion

Die Browser-Tests verwenden Emscripten 7.0.5, Emdawnwebgpu und Tint aus Dawn v20261225.195847, DXC, Node mit Playwright und Chrome. Unter Linux wurde der Pfad des lokalen DXC mit `-Ddxc=...` gesetzt und im externen Dawn-Paket ein Symlink `bin/tint.exe` auf `bin/tint` angelegt. Web-Audio und Physik waren für beide Builds deaktiviert.

```sh
python3 tests/test_webgpu_architecture.py
cmake --build "$WEB" --target webgpu_smoke webgpu_contract_quad textured_cube_webgpu sprite_2d_webgpu webgpu_room_test
KROM_SWIFTSHADER=1 node tests/webgpu_rendergraph.cjs "$WEB/bin" "$BASE/bin"
KROM_SWIFTSHADER=1 node tests/webgpu_rendergraph.cjs "$WEB/bin" "$BASE/bin" --room
git diff --exit-code 34a6bea HEAD -- include src/rendergraph src/renderer src/core src/ecs src/jobs addons/vulkan addons/dx11 shaders
```

Der zweite Build-Pfad ist optional. Für den Raumvergleich im Ausgangsstand nur die Testszene und ihre `web_game`-Zieldefinition ergänzen. `KROM_CAPTURE_DIR` kann auf ein vorhandenes Verzeichnis für die Bildfolgen zeigen. Der Test hält die Simulation anhand der eingereichten Frames auf 60 Hz. Die Messwerte eignen sich für Aufrufzahlen, nicht als FPS-Benchmark.

## Testprotokoll

Die folgenden Zahlen sind JavaScript-API-Aufrufe im neunten eingereichten Frame bei 480 × 300 in Chrome 158 mit SwiftShader. Der Vergleich nutzt die gleichen Assets, Shader, Kameras und Einstellungen. Eine View pro Frame gehört zum Canvas.

| Beispiel | Bind Groups vorher / nachher | Views vorher / nachher | Submissions vorher / nachher |
| --- | --- | --- | --- |
| Texturierter Würfel, Basic | 1 / 0 | 2 / 1 | 1 / 1 |
| Sprite-Beispiel | 18 / 0 | 19 / 1 | 1 / 1 |
| Würfel, Quality mit Effects 15 | 12 / 0 | 1 / 1 | 2 / 1 |

Beim Quality-Würfel blieben fünf indizierte und vier Vollbild-Draws sowie acht Compute-Dispatches erhalten. Cache-Misses treten bei neu belegten Pool-Zielen, neuen Ressourcen und nach Resize auf. Die Aufrufzahlen gelten für die angegebene Stichprobe. CPU- und GPU-Framezeit, Durchschnitts-FPS, 1-%-Low, GPU-Speicherverbrauch sowie Graph- und Shader-Kompilierzeit wurden nicht unter vergleichbaren Echtzeitbedingungen gemessen. Die Tests synchronisieren die Aufnahme mit der Queue.

* Alle vier CTest-Gruppen unter Linux bestanden mit DXC im Suchpfad. Dazu gehören die RenderGraph-, Renderer- und Add-on-Tests. Der erste Lauf ohne auffindbares DXC hatte Shader-Fehler. Die drei zusätzlichen Architekturtests bestanden.
* Chrome mit SwiftShader bestand den Smoke-Test, die Quad-Probe einschließlich Farb- und Tiefen-Readback nach Resize, direkten Compute und indirekten Dispatch mit mehreren Uniform- und Storage-Bindings. Ein provozierter Validierungsfehler ließ weitere Frames zu. Die explizite Zerstörung des aktiven Geräts stoppte die Ausgabe.
* Bei Würfel, Sprites und Quality-Würfel mit Effects 0 und 15 stimmten alle zwölf Canvas-Aufnahmen der Frames 4, 9 und 14 bytegenau überein. Vor Frame 14 wechselte die Größe auf 512 × 320. Eine zwischenzeitliche Abweichung im Sprite-Test um eine Farbstufe wurde durch Beibehalten des bisherigen Mip-Filters behoben. Mit laufender Simulation während der Galerie-Pause verglich der Test teils unterschiedliche Posen. Der Test hält nun auch die Spielticks an und liest das Canvas vor der nächsten Präsentation.
* Beim GI-Raum in Chrome mit SwiftShader waren alle 16 gespeicherten PNG-Paare bytegleich. Die Serie zeigt die ruhende Kamera, die langsame Fahrt, den Halt und den bewegten Schattenwerfer. Die Frames 4 bis 16 sowie 26 bis 30 waren jeweils untereinander identisch. Der Testprozess endete nach der letzten Aufnahme mit Status 143. Der separate Vergleich aller Dateien mit `cmp` bestätigte die Bildgleichheit. Ein regulärer Abschluss dieses Testlaufs ist offen.
* Für Vulkan lief dieselbe Raumgeometrie auf dem Linux-Host mit einer GTX 1660 SUPER, aktivierter GI und festen Zeitschritten. Für die Messung erhielten beide Wrapper in temporären Kopien ein eigenes Szenenziel und identische Aufrufe von `ReadTexturePixels`. Schwarze X11-Mitschnitte und ein erster leerer Readback wurden verworfen. Mit gesetztem Asset-Root wurden 18 vergleichbare Bilder je Stand aufgenommen. Die Abweichung betrug maximal eine von 255 Farbstufen pro Kanal. Zwei Läufe des Ausgangsstands untereinander wichen um bis zu zwei Stufen ab. An der Wand-Boden-Kante ist in beiden Ständen eine feine Linie sichtbar. In der Stichprobe war kein zusätzliches sichtbares Flimmern erkennbar.

Die Bildfreigabe bleibt offen. DirectX 11 stand auf diesem Linux-Host nicht zur Verfügung. Beim Versuch, Chrome mit explizitem Hardware-Vulkan zu starten, verlor die Smoke-Probe das Gerät. Der native Vulkan-Test ist ein separater Test. Weitere offene Prüfungen sind der produktive Browser auf echter GPU, die Projekt-Galerie mit Szenenwechseln und Animationen, wiederholte Initialisierung im selben Modul, Out-of-Memory, ein erzwungener Budget-Fallback, indirektes Zeichnen und allgemeine Storage-Texturen. Die vorhandenen projektbezogenen Browser-, Galerie-, Probe- und Timing-Suiten wurden nicht als bestanden gewertet.
