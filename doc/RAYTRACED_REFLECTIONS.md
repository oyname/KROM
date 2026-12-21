# Raytracing für Spiegelungen

Unter **Projekteinstellungen → Rendering → Spiegelungen → Trace** lässt sich Raytracing wählen. Das Projekt speichert `ssrRayTraced`. Die Einstellung hat Vorrang vor `ssrHiZTrace`. Ältere Projekte behalten ihren bisherigen Modus. Über MCP schaltet `render_settings_set` mit `{"ssr":true,"ssrTrace":"raytraced"}` für die Sitzung um. Zum Vergleich dienen `"linear"`, `"hiz"` und `{"ssr":false}`.

## Funktionsweise und Grenzen

* Der SSR-Pass verfolgt für jedes geeignete Pixel einen reflektierten Strahl durch die gemeinsame Scene BVH. Das läuft in einem Pixelshader ohne Hardware-RT. Eine Szene ohne Alpha-Tests kann bei aktiver GI den günstigeren Shader ohne Alpha-Texturzugriffe verwenden. Ohne verfügbare BVH, Surface-Cache-Add-on oder passende Pipeline bleibt der lineare Pfad verfügbar.
* Die Sichtbarkeit folgt der Geometrie im aktuellen Frame. Der Startpunkt liegt um eine projizierte Pixelhöhe über der Fläche, um Selbsttreffer durch den Versatz der MSAA-Tiefenprobe zu vermeiden. Die Reichweite und Rauheitsgrenze gelten für alle Modi. Die Dicke betrifft nur die Bildschirmraumsuche.
* Ein sichtbarer Treffer nutzt die HDR-Farbe nach Prüfung von Tiefe und Blickrichtung. Am Bildrand und bei Verdeckung übernimmt die Schätzung aus mittlerer Materialfarbe, Emission und Beleuchtung. Bei GI interpoliert der Shader vier Cache-Zellen auf der Trefferebene, verwirft entfernte Anker und blendet zwischen Auflösungsstufen. Ohne GI nutzt er Materialdaten, Umgebungslicht und direkte Lichtquellen. Die Materialtabelle benötigt dabei kein GI-Gitter.
* Ein Fehlschuss lässt Probe oder IBL stehen. Die bestehenden Filter und Materialgewichte bestimmen die Stärke der Spiegelung. TAA arbeitet danach wie bisher. Es gibt keine eigene Reflexionshistorie.
* Die Schätzung außerhalb des Bildes enthält keine hochaufgelösten Texturen oder blickabhängigen Glanzlichter. Verdeckte Flächen können dunkler oder fleckig wirken. Bei fehlenden Cache-Daten ist die direkte Ersatzbeleuchtung unverschattet. Die Sichtbarkeit ist auf die Geometrie der Scene BVH begrenzt, insbesondere bei Figuren mit Skelettanimation auf die dort vorhandenen Schattenwerfer. Es gibt keine rekursiven Spiegelstrahlen.

## Messung auf der GTX 1660

Vulkan, Treiber 610.88, RelWithDebInfo, unsichtbarer Editor, 1181 × 720, unbegrenzte Bildrate, 2× MSAA, TAA, GTAO und Kontaktschatten. GI auf Hoch mit Radiance Cascades, 0,25 m Abstand, 128.000 Strahlen, 0,5 m Zellen. Spiegelungen mit 10 m Reichweite, Rauheitsgrenze 0,5 und Stärke 0,82. Basis des lokalen Branches war `9b93449`.

Je Szene und Modus drei Blöcke mit je 55 Aufwärmframes und 120 Messframes über MCP `frame_stats`, `series` und `gpuPasses`. Reihenfolge Linear, Raytracing, Aus, Raytracing, Linear, Aus, Linear, Raytracing, Aus. Alle Messblöcke meldeten abgeschlossene Shader-Kompilierung. GPU gesamt ist der Median von `gpuFrameMs`, P95 dessen 95. Perzentil. Spiegelungen sind der Median der je Frame addierten Zeiten für SsrResolve, SsrTrace, SsrFilter und SsrComposite. Kosten im opaken Pass und für die gemeinsame BVH sind dort nicht enthalten. FPS ergeben sich aus 1000 geteilt durch die mittlere Framezeit.

| Szene | Modus | GPU gesamt (ms) | P95 (ms) | Spiegelungen (ms) | davon Trace (ms) | FPS |
|---|---|---:|---:|---:|---:|---:|
| Level 3 | Aus | 12,83 | 14,82 | 0 | 0 | 72,34 |
| Level 3 | Linear | 14,67 | 15,83 | 1,26 | 0,77 | 64,40 |
| Level 3 | Raytracing | 14,86 | 16,69 | 1,60 | 1,09 | 63,63 |
| Room 2 | Aus | 10,85 | 13,63 | 0 | 0 | 78,24 |
| Room 2 | Linear | 12,69 | 15,66 | 1,88 | 1,11 | 68,31 |
| Room 2 | Raytracing | 12,81 | 15,72 | 1,81 | 1,10 | 67,13 |

Die gesamte GPU-Zeit schwankt auch außerhalb der Reflexionspässe. Im bewegten Level 3 variierte die mediane GPU-Zeit zwischen den drei Raytracing-Blöcken von 14,61 bis 15,44 ms. Die Differenz von 0,19 ms zur gesamten GPU-Zeit mit Linear-SSR ist daher nur ein Anhaltspunkt. Die Reflexionspässe selbst dauerten im Median 0,34 ms länger.

## Testaufbau in einer Kopie des DemoProject

* Level 3 lief im Spielmodus mit der vorhandenen Spiegelkugel bei (0, 0, −4,25). Der StressSpawner startete im Modus PerScript mit 500 Drachen und 500 Autos. Zwei zusätzliche rotierende Quader bei (±2, 0, 0,9) hinter der Kamera am Ursprung trugen rote und türkise emittierende Materialien. Nur im Raytracing-Modus waren ihre Spiegelbilder erkennbar. Die Drehungen liefen während der Messungen weiter. Die Aufnahmen zeigen daher verschiedene Phasen.
* Für die Kamerafahrt im Szenenfenster blieben die Objekte stehen. Sechs Aufnahmen mit je 0,13 m seitlichem Kameraschritt zeigten beide Spiegelbilder durchgehend. Auch bei ausgeschalteter GI blieben beide Quader sichtbar.
* Room 2 erhielt dieselbe Kugel mit Skalierung 0,6 bei (5,7, 2,1, −13,7). Die Kamera bei (6,36, 2,37, −15,73) blickte auf die Kugel. Im Szenenfenster erschien die verdeckte Raumgeometrie. Die Interpolation milderte das zunächst deutliche Zellraster auf den Wänden.
