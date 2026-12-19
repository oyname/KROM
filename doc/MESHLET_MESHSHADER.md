# Mesh-Shader in KROM

## Auswahl und Rückfall

Mit `KROM_MESHLET_PATH=auto` oder ohne Umgebungsvariable nutzt der Forward-Renderer den Mesh-Pfad für geeignete Draws. Die Modi `mesh`, `compute` und `direct` erlauben Vergleichsläufe. Im Editor kann `gpu_draw_settings` den Modus zur Laufzeit wechseln. Für einen Test der Geräteinitialisierung ohne optionale Erweiterung vor dem Start `KROM_DISABLE_MESH_SHADER=1` setzen.

Die Mesh-Variante benötigt Vulkan 1.2, `VK_EXT_mesh_shader`, Task- und Mesh-Shader sowie die vorhandene GPU-Occlusion mit indirekten Argumenten. `VulkanMeshShader.hpp` prüft die Grenzen für 32 Threads, Payload, Ausgabespeicher, 64 Vertices und 124 Dreiecke. Größere bereits importierte Meshlets und zu große Dispatches nutzen den bisherigen Pfad.

Der Task-Shader nutzt die Instanzzahl und den Objektindex aus der jeweiligen Region des GPU-Argumentpuffers. Phase 1 prüft Frustum und Kegel. Der späte Tiefenpass und der Opaque-Pass prüfen zusätzlich gegen die Hi-Z-Pyramide aus Phase 1. Beide Implementierungen verwenden dafür `meshlet_common.hlsl`. Der Mesh-Shader liest Vertexdaten aus dem vorhandenen Vertexpuffer. Die drei eingebauten Varianten verwenden dieselben Transformationen wie PBR, Lit und Unlit. Der Pixelshader übernimmt weiterhin den Alpha-Test.

Im Jobpuffer belegt Compute den vorderen Teil. Nur diese Jobs bekommen Bereiche in den Indexpuffern A/B und durchlaufen die FINISH-Kernel. Mesh-Draws lesen den hinteren Teil über einen Jobindex. Die ursprünglichen Argumente bleiben für einen Rückfall bei fehlender Pipeline erhalten. Schattenpässe, Skinning, mehrere Instanzen und eigene Vertex-Transformationen wie Morphing bleiben auf dem bisherigen Pfad. DX11 läuft weiter über Compute oder direkte Draws.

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
