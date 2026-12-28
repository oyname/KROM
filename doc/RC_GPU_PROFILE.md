# GPU-Zeiten von Radiance Cascades

RC bleibt der Standard für neue Projekte. Die Auswahl bestehender Projekte bleibt erhalten. Screen Probes und DDGI bleiben verfügbar. Beide folgenden Umgebungsvariablen sind optional und standardmäßig aus.

- `KROM_RC_PROFILE=1` ersetzt beim Start die bisherigen Zeitgruppen durch GPU-Zeitstempel pro Compute-Dispatch. Die Namen im Frame-Profiler und in der MCP-Ausgabe von `frame_stats` enthalten den Kernel, die Shader-Variante und den Index. Der Index steht bei Gather, ClearBins, Accumulate, Merge und Reduce für die Kaskade, bei EmitterPower und EmitterSelect für den Sortierschritt. Die Ausgabe und die nachfolgenden Grafikpässe behalten ihre Messpunkte. Zeitstempel haben selbst Kosten.
- `KROM_RC_EDGE_ROWS=1` lässt den Shader bei schlecht passenden Nachbarn vier Texel je Zeile der 4×4-Umgebung gemeinsam abarbeiten. Die Reihenfolge der 16 Beiträge, Tiefenprüfung und Gewichte bleiben im Quelltext gleich. Das Strahlenbudget bleibt unverändert.

## Vulkan unter Linux am 28. Dezember 2026

GTX 1660 SUPER, Release, 1244 × 672, 2× MSAA, TAA und SSR. Level 3 mit GI Fast und deaktivierter adaptiver Halbkugel. Modus 2 in einer Testkopie mit 500 Autos und 500 Drachen. Fünf Aufnahmen bei Stillstand, 16 Rotationsschritte zu je 10 ms Simulationszeit, sechs nach dem Anhalten. Anschließend kontinuierliche Drehung. GPU-Mediane aus fünf Messfenstern zu je 60 Bildern mit detaillierter Zeitmessung. Zweite Referenz mit zehn Fenstern. Separate Mediane sind nicht additiv. Temporal ist im Upsample-Pass enthalten. Der Surface Cache wird von mehreren Verfahren genutzt und separat gemessen.

| GPU-Zeit in ms | Referenz | Kantenfilter | Zweite Referenz |
|---|---:|---:|---:|
| RC-Strahlen | 0,845 | 0,863 | 0,840 |
| Akkumulation | 0,177 | 0,178 | 0,181 |
| Kaskaden zusammenführen | 0,306 | 0,286 | 0,283 |
| Hochskalieren inkl. Temporal | 0,322 | 0,292 | 0,320 |
| RC mit Filtern | 2,288 | 2,242 | 2,325 |
| Gesamtes Bild | 10,916 | 10,929 | 10,989 |

Der separate SurfaceCacheRayTrace-Pass lag in der ersten Referenz bei 1,237 ms. Ein spezialisierter RC-Strahlenshader erzielte im ersten Vergleich 0,784 ms und bei umgekehrter Testreihenfolge 0,840 ms gegenüber 0,840 ms. Er wurde ebenso entfernt wie die Variante mit gemeinsamer Dekodierung der Beleuchtungswerte, die keinen Vorteil zeigte.

## Bildfolgen und Entscheidung

GI High ohne Fast. Sechs Aufnahmen in Ruhe, fünf während einer Kamerafahrt über 0,30 Einheiten und acht nach dem Anhalten. Mittlere absolute RGB-Änderung je Kanal zwischen aufeinanderfolgenden Aufnahmen auf der Skala 0 bis 255. Die Aufnahmeintervalle variieren. Die FPS sind Editor-Mediane aus drei Fenstern zu je drei Sekunden. Bei der weißen Testkopie wurden Texturen durch ein einfarbiges Material ersetzt. Während eines Teils der Vergleichsmessungen lief ein Build. Die kleinen FPS-Unterschiede lassen sich dem Filter daher nicht sicher zuordnen.

| Region | FPS vorher / nachher | Ruhe vorher / nachher | Stopp vorher / nachher |
|---|---:|---:|---:|
| Room 2, weiße Wand | 103,40 / 102,53 | 0,058 / 0,061 | 0,188 / 0,176 |
| Testkopie, weißer Boden | 128,03 / 123,91 | 0,013 / 0,020 | 0,073 / 0,060 |
| Autoszene, Kugel | 101,72 / 100,03 | 0,017 / 0,018 | 0,038 / 0,041 |

Kein belegter FPS-Gewinn. In Level 3 gab es bei Drehung im ausgewerteten Bildbereich rund 312 statt 305 kurze Helligkeitsumkehrungen über 20 Stufen pro Bild. Diese Kennzahl erfasst auch bewegte Konturen und liefert keinen eindeutigen Flimmernachweis. Die Bildstabilität ist damit nicht abschließend bestätigt. Der Kantenfilter bleibt deaktiviert. Der Vergleich unter DirectX 11 steht aus. Die früher gemeldeten DDGI-Kacheln und aufgehellten Kanten sind von den RC-Änderungen unberührt.
