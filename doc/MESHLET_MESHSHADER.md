# Mesh-Shader in KROM

## Auswahl und Rückfall

Mit `KROM_MESHLET_PATH=auto` oder ohne Umgebungsvariable nutzt der Forward-Renderer den Mesh-Pfad für geeignete Draws. Die Modi `mesh`, `compute` und `direct` erlauben Vergleichsläufe. Im Editor kann `gpu_draw_settings` den Modus zur Laufzeit wechseln. Für einen Test der Geräteinitialisierung ohne optionale Erweiterung vor dem Start `KROM_DISABLE_MESH_SHADER=1` setzen.

Die Mesh-Variante benötigt Vulkan 1.2, `VK_EXT_mesh_shader`, Task- und Mesh-Shader sowie die vorhandene GPU-Occlusion mit indirekten Argumenten. `VulkanMeshShader.hpp` prüft die Grenzen für 32 Threads, Payload, Ausgabespeicher, 64 Vertices und 124 Dreiecke. Größere bereits importierte Meshlets und zu große Dispatches nutzen den bisherigen Pfad.

Der Task-Shader nutzt die Instanzzahl und den Objektindex aus der jeweiligen Region des GPU-Argumentpuffers. Phase 1 prüft Frustum und Kegel. Der späte Tiefenpass und der Opaque-Pass prüfen zusätzlich gegen die Hi-Z-Pyramide aus Phase 1. Beide Implementierungen verwenden dafür `meshlet_common.hlsl`. Der Mesh-Shader liest Vertexdaten aus dem vorhandenen Vertexpuffer. Die drei eingebauten Varianten verwenden dieselben Transformationen wie PBR, Lit und Unlit. Der Pixelshader übernimmt weiterhin den Alpha-Test.

Im Jobpuffer belegt Compute den vorderen Teil. Nur diese Jobs bekommen Bereiche in den Indexpuffern A/B und durchlaufen die FINISH-Kernel. Mesh-Draws lesen den hinteren Teil über einen Jobindex. Die ursprünglichen Argumente bleiben für einen Rückfall bei fehlender Pipeline erhalten. Schattenpässe, Skinning, mehrere Instanzen und eigene Vertex-Transformationen wie Morphing bleiben auf dem bisherigen Pfad. DX11 läuft weiter über Compute oder direkte Draws.

## Zähler im Editor

Im Ansichtsmenü oben rechts schaltet **Meshlet-Zähler** die Statistik in der verschiebbaren FPS-Anzeige ein. Die Anzeige zählt die nach dem Culling verbleibenden Meshlets des undurchsichtigen Hauptpasses. Schatten, Tiefenvorpässe und direkt gezeichnete Objekte zählen nicht mit. Die farbige Ansicht **Meshlets** verwendet einen eigenen Indexpuffer und deaktiviert das Meshlet-Culling. **Drahtgitter (Wireframe)** zeigt unabhängig davon die Dreieckskanten der Szene.

Die Zahlen stammen aus dem verzögerten GPU-Readback. Der Compute-Pfad erfasst seine Werte während der zweiten Phase. Für Task-Shader wiederholt ein Diagnose-Kernel die Sichtbarkeitsprüfung mit derselben LOD-Wahl, dem gleichen Argumentpuffer und der gleichen Hi-Z-Pyramide. Er erzeugt keine Geometrie. Der zusätzliche Rechenaufwand fällt nur bei eingeschaltetem Zähler oder einer MCP-Abfrage an. Bei einem Rückfall auf die reguläre Pipeline werden unsichere Zahlen ausgeblendet.

## Prüfung

1. Im Editor die Testkamera setzen und die Szene unverändert lassen. Mit `gpu_draw_settings` die Optionen `occlusion` und `meshlets` einschalten. Für jeden Wechsel `reset` setzen und die Aufwärmphase abwarten.
2. `compute`, `mesh` und `direct` vergleichen. Bei `mesh` prüfen, dass `meshShaderDraws` tatsächlich steigt. `meshShaderItems` zählt geplante Objekte, auch wenn sie später verdeckt sind. Die genauen Dreieckszähler des Compute-Pfads werden bei Mischbetrieb ausgeblendet.
3. `frame_stats` mit `series` und `gpuPasses` sowie `gpu_timeline` aufnehmen. Neben Culling und Geometriepässen auch die gesamte GPU-Zeit vergleichen. Für die Bilder alle Pixel zählen, bei denen mindestens ein RGB-Kanal um mehr als vier Stufen abweicht. Eine Wiederholung desselben Pfads zeigt den Einfluss zeitlicher Effekte.
4. Mit `KROM_VALIDATION=1` DX11, Vulkan und Vulkan mit deaktivierter Erweiterung starten. Ein simulierter Rückfall prüft die Funktion. Für Leistungsaussagen über integrierte oder ältere GPUs sind Messungen auf den jeweiligen Geräten erforderlich.

## Abnahme auf der GTX 1660

Ausgangspunkt war der zusammengeführte Stand von PR #150 (`81f47f1`). Getestet wurde mit Ninja, RelWithDebInfo, Vulkan und zwei parallelen Build-Jobs. Im Vulkan-Editor war die Validierung eingeschaltet. Die Messung bezieht sich auf die vom Nutzer eingestellte Ansicht von `DemoProject/car`, 1244 × 720 Pixel, ohne Play-Modus. Kameraposition (4,24934 / 61,3346 / 17,7265), Pitch −5,64999°, Yaw 2187,78°, FOV 60°.

Die Messfolge war Compute, Mesh, Mesh, Compute. Pro Lauf wurden nach der Aufwärmphase 90 Frames mit `frame_stats` und separat acht Frames mit `gpu_timeline` aufgenommen. Die Tabelle zeigt je Pfad den Median über beide Läufe. Der Vergleich nutzt denselben Build mit umgeschaltetem Pfad. Die Messungen vergleichen keine unterschiedlichen Git-Stände.

| Messgröße | Compute | Mesh |
|---|---:|---:|
| GPU pro Frame | 10,54 ms | 10,22 ms |
| GPU für beide Culling-Pässe | 0,28 ms | 0,16 ms |
| GPU für Culling, beide Tiefenpässe und Opaque zusammen | 1,55 ms | 1,30 ms |
| Grafik-Command-Buffer laut GPU-Timeline | 10,19 ms | 9,93 ms |
| CPU für die Aufzeichnung der Renderbefehle | 16,08 ms | 13,85 ms |
| Aktive Indexpuffer A/B über alle Frame-Slots und Ansichten | 8 340 216 Byte | 0 Byte |

Für diese Ansicht wechselten 22 Objekte auf den Mesh-Pfad. Der Zähler für fehlgeschlagene Pipeline-Bindungen blieb bei null. Die Auto-Auswahl verwendete ebenfalls den Mesh-Pfad. Im direkten Pfad lag der Median eines einzelnen 90-Frame-Laufs bei 9,97 ms GPU-Zeit. Die Laufzeiten schwanken. Die Messung belegt keinen allgemeinen FPS-Vorteil. Bei aktivem Smooth VSync und 144 Hz zeigten separate Läufe über 120 Frames rund 49,5 FPS auf beiden Pfaden. Die Ursache des Unterschieds zu früher beobachteten 74 FPS wurde nicht isoliert.

**Bildvergleich.** Bei 895 680 Pixeln wichen in den Paaren A und B jeweils 934 und 30 Pixel in mindestens einem RGB-Kanal um mehr als vier Stufen ab. Zwei Aufnahmen desselben Pfads unterschieden sich an 548 Pixeln bei Compute und 264 Pixeln bei Mesh. In einer zweiten Serie mit je acht Aufnahmen unterschied sich der Median der Farbwerte an 76 Pixeln um mehr als vier Stufen. Die pro Kanal beobachteten Wertebereiche lagen an keinem Pixel um mehr als vier Stufen auseinander. Die maximale Lücke betrug zwei Stufen. Einzelbilder sind damit nicht pixelidentisch. Die Schwankungen sind mit zeitabhängigen Effekten vereinbar, einzelne Ursachen wie Himmel oder GI wurden nicht getrennt gemessen.

**Tests und Grenzen.** `krom_tests`, `krom_build_tools_tests`, `krom_engine_paths_tests` und `krom_sdk_abi_tests` wurden direkt gestartet und bestanden. 38 neue Prüfungen decken unter anderem Teilsupport, Gerätegrenzen, Layouts, Budget, Pipeline-Schlüssel und Shader-Kompilierung ab. DXC und `spirv-val` akzeptierten den Task-Shader und alle drei Mesh-Varianten. In den geprüften Editor-Logs erschienen keine Vulkan-Validierungsfehler oder D3D11-Debug-Layer-Meldungen. Die Testkopie meldete fehlende Gameplay-Skripte und beim Start eine Warnung zum ShaderRuntime-Shutdown.

DX11 mit Debug-Layer und Vulkan mit deaktivierter Erweiterung starteten und akzeptierten den Wechsel zum direkten Pfad. In den Startansichten dieser separaten Läufe waren keine Meshlet-Jobs aktiv. Der Compute-Pfad mit sichtbaren Meshlets wurde über die manuelle Auswahl im Vulkan-Editor und die DX11-Kernel über WARP geprüft. Eine ältere oder integrierte GPU stand nicht zur Verfügung. Ein separater DX11-Bildvergleich gegen einen früheren Build steht aus.

## Stresstest in Level 3 mit Dragon und Car

Auf der GTX 1660 liefen im unsichtbaren Vulkan-Editor über MCP 500 Drachen und 500 Autos. Die Spielkamera blieb unverändert bei 1244 × 720 Pixeln. Die Modelle stehen beim Start still. Taste 1 dreht sie per Einzelskript, Taste 2 über eine gemeinsame Schleife und Taste 3 stoppt die Rotation. Die Testszene bleibt lokal im DemoProject.

Die 240 vorderen Modelle verwenden eigene Materialinstanzen mit versetzten Texturkoordinaten. Die übrigen 760 teilen sich ihre Materialien. So bleiben Instancing und Meshlet-Culling in derselben Ansicht aktiv. Die Haut und die Hörner von 120 Drachen, 120 Autos und eine Kugel ergeben 361 Meshlet-Jobs. Die Augen sind zu klein für die Meshlet-Schwelle. Beim früheren Test mit 5.000 Würfeln war nur die Kugel geeignet. Die beiden Szenen unterscheiden sich auch bei Objektzahl und Animation. Für den Leistungsvergleich zählt ausschließlich der Wechsel des Pfades bei identischem Szeneninhalt.

### Messung ohne Vulkan-Validierung

Je Pfad zwei Läufe mit je 90 Frames nach dem Aufwärmen, Reihenfolge Compute, Mesh, Mesh, Compute. FPS aus der mittleren Framezeit je Lauf, Zeitwerte als Median je Lauf. Die Tabelle zeigt das Mittel der beiden Laufwerte. Die Bildrate war unbegrenzt.

| Messgröße bei den Projekteinstellungen | Compute | Mesh |
|---|---:|---:|
| FPS | 42,7 | 47,1 |
| GPU pro Frame | 22,87 ms | 20,52 ms |
| GPU für beide Culling-Pässe | 3,09 ms | 0,21 ms |
| GPU für Culling, beide Tiefenpässe und Opaque | 10,64 ms | 8,64 ms |
| CPU für die Aufzeichnung der Renderbefehle | 10,85 ms | 12,25 ms |
| Aktive Indexpuffer A/B | 166 093 200 Byte | 0 Byte |

In dieser Ansicht lieferte Mesh rund 10,4 % mehr FPS. Die CPU benötigte für die Aufzeichnung mehr Zeit. Im separaten Versuch ohne indirekte Beleuchtung erreichte Mesh 72,8 bis 73,7 FPS und Compute 64,6 bis 72,0 FPS. Ohne GI, SSR, GTAO, Kontaktschatten, TAA und Mehrfachabtastung war Compute mit 86,9 bis 95,2 FPS schneller als Mesh mit 72,7 bis 73,9 FPS. Beide Bildpaare dieser reduzierten Konfiguration waren RGB-identisch. Der Editor meldete nach dem Zurücksetzen die ursprünglichen Projekteinstellungen und den Pfad Auto.

### Kontrollmessung mit Vulkan-Validierung

Bei je drei Läufen über 120 Frames lag der Median bei 11,6 FPS für Compute und 22,1 FPS für Mesh. Die GPU-Zeit betrug 25,89 bzw. 21,28 ms. Die separate GPU-Timeline über acht Frames ergab 23,98 bzw. 21,86 ms für den Grafik-Command-Buffer. Beim Anlaufen des Mesh-Pfads wurden 1.080 Pipeline-Rückfälle gezählt. Der Zähler blieb während aller Messläufe konstant. Ohne Validierung blieb er bei null. Kein Meshlet-Job überschritt das Budget.

Bei den Projekteinstellungen unterschieden sich im ersten Bildpaar 2.608 von 895.680 Pixeln um mehr als vier RGB-Stufen. Zwei Aufnahmen desselben Pfads unterschieden sich an 2.429 bzw. 1.031 Pixeln. Im Vergleich der Medianbilder aus je neun Aufnahmen lagen 374 Pixel über der Schwelle. An vier Pixeln lagen die beobachteten Wertebereiche mindestens eines Kanals um mehr als vier Stufen auseinander. Die Ursache dieser Restabweichung ist offen.

## Automatische Detailstufen für statische Meshes

Beim Laden erzeugt `EnsureMeshlets` mit meshoptimizer bis zu vier vereinfachte Indexlisten und die zugehörigen Meshlets pro geeignetem Teilmodell. Alle Stufen referenzieren dieselben Vertices. Offene Ränder bleiben fixiert. Der Fehler wird relativ zum Original ermittelt, mit Gewichtung für Normalen und UVs. Bestehende `.kmesh`-Dateien bleiben lesbar. Die zusätzlichen Stufen werden beim Laden neu erzeugt. Das kostet Ladezeit und RAM.

Die Auswahl berücksichtigt Auflösung, Projektion ohne TAA-Versatz, vordere Grenze der Welt-Bounding-Box, Abstand zur Bildmitte und Skalierung. Standard sind 0,75 Pixel geschätzter Fehler. Das ist keine Garantie für identische Pixel an Kanten. Mit `gpu_draw_settings` lässt sich der Wert über `lodPixels` zwischen 0 und 4 einstellen. `lod:false` oder 0 zeichnet die Originalgeometrie. Der Schalter gibt bereits angelegte Daten nicht frei.

Unter **Projekt → Projekt-Einstellungen → Rendering → Geometrie → Automatisches LOD** lässt sich die Vereinfachung direkt in der Szene und im Play-Modus vergleichen. **Übernehmen** speichert die Auswahl in `settings.rendering.automaticMeshLod` der `krom-project.json`. Schließen ohne Übernehmen verwirft die Vorschau. Die Einstellung gilt auch für das eigenständige Spiel. Bei älteren Projekten ohne diesen Eintrag ist LOD eingeschaltet. Die Option bleibt auch ohne GPU-Culling oder Mesh-Shader verfügbar.

Die CPU wählt die Stufe vor dem Instancing. Nahe und entfernte Instanzen desselben Modells können unterschiedliche Stufen nutzen. Gleiche Stufen werden innerhalb kompatibler Gruppen zusammengefasst. Für einzelne Mesh-Draws kann der Task-Shader zwischen zwei benachbarten Stufen im Pool wählen. Dafür verwendet er denselben Fehlerwert wie die CPU. Die Auswahl gilt auch für die Tiefenpässe. Im Modus `auto` werden vereinfachte Teilmodelle mit höchstens 1.024 Dreiecken direkt über ihren Indexpuffer gezeichnet. Die Verdeckungsprüfung pro Objekt bleibt aktiv. Bei erzwungenem `mesh` und `compute` entfällt diese Schwelle.

Der indexierte Pfad funktioniert auch ohne Mesh-Shader. Bei fehlendem LOD-Indexpuffer bleibt die volle Geometrie erhalten. Berücksichtigt werden opake Dreieckslisten mit den markierten Standardshadern. Unter anderem behalten Skinning, Vertexfarben, Alpha-Test, eigene Vertextransformationen, Meshlet-Debugansicht sowie Teilmodelle unter 256 Dreiecken die Originalgeometrie. Die Geometrie für Schatten, Physik und GI bleibt unverändert.

### Level 3 mit 500 Drachen und 500 Autos

MCP im unsichtbaren Vulkan-Editor, GTX 1660, 1244 × 720, unbegrenzte Bildrate, normale Projektbeleuchtung, keine Validierung während der Zeitmessung. Isolierte Szenenkopie mit stillstehenden Modellen. Startkamera am Ursprung. Fernkamera bei (114,874 / 56,1573 / −158,24), Quaternion (−0,088088 / 0,885252 / 0,187198 / 0,416565), FOV 60°.

Je Kamera im selben Build abwechselnd LOD aus, an, an, aus. Je Lauf mindestens 36 Frames Aufwärmzeit und 90 Messframes. Die FPS ergeben sich aus der mittleren Framezeit je Lauf. Bei Zeiten zählt der Median je Lauf. Angegeben ist jeweils der Mittelwert der zwei Läufe. Die Geometriezeit umfasst beide Culling- und Tiefenpässe sowie den Opaque-Pass.

| Kamera und Modus | FPS aus → an | GPU gesamt in ms | GPU Geometrie in ms | CPU Befehlsaufzeichnung in ms |
|---|---:|---:|---:|---:|
| Start, Auto | 39,2 → 51,5 | 23,47 → 18,63 | 9,98 → 5,41 | 13,14 → 12,09 |
| Ferne, Auto | 64,2 → 73,0 | 11,92 → 8,06 | 6,81 → 3,16 | 12,70 → 10,51 |
| Ferne, Compute | 72,1 → 74,6 | 12,51 → 6,35 | 7,76 → 1,82 | 10,93 → 10,52 |
| Ferne, direkt | 95,7 → 93,4 | 9,60 → 5,65 | 4,95 → 1,25 | 7,86 → 7,95 |

Die erzwungenen Pfade wurden vor Einführung der nur für Auto geltenden Schwelle gemessen. Ohne diese Schwelle sank in der Fernansicht die GPU-Zeit bei Auto von 10,54 auf 7,22 ms, während die Bildrate von 70,6 auf 69,3 FPS fiel. Beim direkten Zeichnen sinkt die GPU-Zeit deutlich, die Bildrate fällt leicht. In der Fernansicht verdecken sich kaum Objekte. Der direkte Pfad umgeht auch die GPU-Verdeckungsprüfung.

Ein einzelner Referenzlauf mit dem alten Editor vor dem Umbau ergab 42,2 FPS am Start und 52,4 FPS in der Ferne. Die CPU-Zeiten schwankten zwischen Sitzungen, und der Editor rundete die gespeicherte Fernkamera beim Laden geringfügig. Der Vergleich in der Tabelle verwendet innerhalb jeder Folge exakt dieselbe Kameratransformation.

| Vor der GPU-Sichtprüfung | Originaldreiecke | Ausgewählte Dreiecke | Reduzierte Teilmodellinstanzen | Davon in Instanzgruppen | Opaque-Draws aus → an |
|---|---:|---:|---:|---:|---:|
| Start | 7.694.360 | 1.786.240 | 1.465 | 1.140 | 485 → 487 |
| Ferne | 6.858.660 | 1.094.690 | 1.361 | 1.000 | 485 → 490 |

Bei deaktivierter Erweiterung meldete Auto in der Fernansicht 0 Mesh- und 121 Compute-Jobs mit derselben Dreieckszahl wie oben. Auch der direkte Pfad lief ohne Erweiterung. Die Vulkan-Validierung meldete in beiden Konfigurationen keine Fehler. Dieser Test auf derselben GTX 1660 simuliert die fehlende Erweiterung. Er misst keine andere Grafikkarte.

### Bild und Speicher

Ohne GI, SSR, GTAO, Kontaktschatten, TAA und Mehrfachabtastung waren die Fernbilder mit LOD in den Modi Auto, Mesh, Compute und direkt RGB-identisch. Zwischen Original und LOD unterschieden sich dabei 12.015 von 895.680 Pixeln um mehr als vier Stufen in mindestens einem Kanal (1,34 %). Der mittlere absolute Unterschied betrug 0,32 von 255 pro Kanal. Mit den Projekteinstellungen waren es im ersten Fernbildpaar 15.985 Pixel, bei zwei Aufnahmen ohne LOD 3.438 Pixel.

Mit `gpu_draw_settings` und `lodMemory:true` wurden für alle geladenen Mesh-Assets 16 zusätzliche Stufen mit 250.616 Byte CPU-Vektorkapazität gemessen. Darin stecken 150.696 Byte Indizes und 97.872 Byte Meshlet-Daten. Die Daten werden pro Teilmodell geteilt. Die GPU lädt Stufen nach Bedarf. Der tatsächliche VRAM-Verbrauch hängt unter anderem von Poolgrößen und Ausrichtung ab.

Die separaten Compute-Indexpuffer A/B belegten im frischen Fernlauf mit LOD 25.504.560 Byte, bei voller Geometrie 166.093.200 Byte. Nach erneutem Einschalten von LOD blieben die größeren Puffer reserviert. Der reine Mesh-Pfad brauchte keine A/B-Puffer. Diese Werte betreffen nur die genannten Daten und erlauben keine Aussage zum gesamten VRAM-Verbrauch.

## Vulkan-CPU-Zeit für Renderbefehle in Level 3

Die Messung verwendet die beiden Kameras und die isolierte Szenenkopie aus dem LOD-Test. Ausgangspunkt ist `c18e0f5`. Der Vulkan-Editor lief jeweils einzeln mit `--hidden` und MCP, RelWithDebInfo, GTX 1660, 1244 × 720, unbegrenzte Bildrate. Auto-Pfad, Meshlets, Verdeckungsprüfung, LOD bei 0,75 Pixeln, GI, 2× MSAA, TAA, SSR, GTAO und Kontaktschatten blieben für alle Zeitmessungen aktiv.

Pro Zeile und Kamera wurden zweimal 90 Frames mit `frame_stats` und `series=true` erfasst, jeweils nach mindestens 45 Aufwärmframes. CPU ist der Median von `recordMs` in Millisekunden. Die FPS ergeben sich aus 1000 geteilt durch den Mittelwert von `frameMs`. Die Schritte bauen aufeinander auf.

| Stand | CPU Start (ms) | FPS Start | CPU Ferne (ms) | FPS Ferne |
|---|---:|---:|---:|---:|
| Ausgangspunkt | 11,34 | 49,49 | 10,68 | 70,97 |
| 1. Mesh-Pipelines pro Material und Pass wiederverwenden | 9,22 | 45,62 | 8,91 | 84,96 |
| 2. Bereits verwendete Texturen und Puffer über Handle-Index finden | 8,81 | 39,75 | 8,36 | 89,55 |
| 3. Texturlayout einmal auflösen und Deskriptorprüfung vereinfachen | 8,00 | 49,19 | 7,62 | 95,53 |
| Versuch mit verzögerter Materialbindung, verworfen | 7,94 | 37,11 | 7,58 | 95,91 |
| Schritt 3 nach Rücknahme, neuer Prozess | 7,79 | 35,33 | 7,55 | 96,00 |
| Schritt 3 erneut, neuer Prozess | 7,98 | 48,27 | 7,40 | 97,93 |

Die drei Messungen des Endstands umfassen zusammen 540 Frames je Kamera. Am Start sinkt der CPU-Median um 30,2 % auf 7,92 ms, das 95. Perzentil von 13,56 auf 9,11 ms. In der Ferne sinkt der Median um 29,4 % auf 7,54 ms, das 95. Perzentil von 13,58 auf 7,98 ms. Die Fernansicht erreicht 96,48 FPS (+35,9 %).

Am Start sinkt die zusammengefasste Bildrate auf 43,26 FPS (−12,6 %). Ein 90-Frame-Block erreichte bei 7,78 ms CPU-Zeit nur 27,25 FPS. Die GPU-Zeit stieg in diesem Block von etwa 18 auf 39 ms. Die GPU-Messungen zeigen hohe Zeiten für `SurfaceCacheRayTrace` und `RadianceCascades`. In drei zusätzlichen Blöcken zu je 90 Frames am Ende des letzten Starttests lagen die FPS bei 53,62, 54,00 und 55,90. Diese längere Stichprobe zählt separat. Die Ursache des sporadischen GPU-Einbruchs ist offen. Die Messung belegt keinen FPS-Gewinn am Start.

### Bildkontrolle

Kamera, Projekteinstellungen, sichtbare Proxys, LOD-Dreiecke, Instancing und Opaque-Draws stimmten mit dem Ausgangspunkt überein. Beide Tiefendurchgänge blieben erhalten. Mit den zeitabhängigen Effekten betrug der mittlere absolute RGB-Unterschied der ersten Aufnahmen zum Ausgangspunkt am Ende höchstens 0,136 von 255 am Start und 0,051 in der Ferne. Auch zwei Aufnahmen desselben Builds unterscheiden sich.

Eine separate Bildkontrolle ohne GI, SSR, GTAO, Kontaktschatten, TAA und Mehrfachabtastung ergab nach jedem Schritt in beiden Ansichten exakt gleiche RGB-Werte. Die Kontrollbilder und der zusätzliche Lauf mit aktivierter Vulkan-Validierung fließen nicht in die Leistungsmessung ein. Die Validierung meldete keine Fehler.
