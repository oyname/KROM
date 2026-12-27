# Rendering-Versuche auf der GTX 1660 SUPER

Stand 27.12.2026, Referenz 49df4f0. Alle Versuche sind standardmäßig aus.
In der ersten Messreihe bei gemeinsamer Aktivierung aller fünf Desktop-Änderungen fiel die Bildrate in Room 2
um rund 3 %. Diese Kombination ist für die Auslieferung gesperrt, bis der Verlust
behoben und die Bildqualität auf beiden Desktop-Backends geprüft ist.

## Desktop

Die folgenden CMake-Optionen einzeln mit `-DNAME=ON` in einem eigenen Build-Verzeichnis setzen.
Das Vergleichsprojekt unverändert lassen. Die Schalter ändern teilweise die Struktur von
GPU-Ressourcen, daher alle Komponenten desselben Builds zusammen verwenden.

| Schalter | Verhalten | Noch gezielt zu prüfen |
|---|---|---|
| KROM_EXPERIMENT_SSR_BUFFER | Der horizontale Vulkan-Filter liest gepackte Treffer direkt. Bei fehlender Pipeline bleibt der Texturpfad erhalten. | Kosten von Trace, Filter und Composite zusammen bei 1080p und 4K. |
| KROM_EXPERIMENT_POSE_REFIT | Vergleicht Knochen pro Instanz und aktualisiert zusammenhängende Bereiche je Baumebene. Bei Poolwechsel oder ausstehendem Upload erfolgt ein vollständiges Update. | 1, 8 und 32 bewegte von 32 Figuren, auch außerhalb der Kamera. |
| KROM_EXPERIMENT_MIRROR_MOTION | Ein vorheriger ungefilterter Reflexionstreffer für glatte, ortsfeste Ebenen im Vulkan-Compute-Pfad. Prüft unter anderem Sicht, Kamera, Instanz, Dreieck und Ebene. | Leuchtfläche vor einem Spiegel, abrupter Stopp, Restspur nach 1, 2 und 4 Bildern, Wechselwirkung mit TAA. |
| KROM_EXPERIMENT_RAY_OFFSET | Präzisionsabhängiger Ursprung für Sekundärstrahlen. Bei Reflexionen bleibt der MSAA-Mindestabstand. | Dünne Wand, Kontaktkante, große Weltkoordinaten, Selbstverschattung. |
| KROM_EXPERIMENT_REFLECTION_SHADOW | Ein Sichtbarkeitsstrahl zur stärksten Lichtquelle bei einem fehlenden Reflexions-Cacheeintrag. | Verdeckte Nische, Lichtwechsel und Kosten beim Schwenken. |
| KROM_EXPERIMENT_REFLECTION_MARKERS | Markiert diese fehlenden Einträge magenta. Hat Vorrang vor der Schattenoption. | Reiner Diagnosemodus, bei Bildvergleichen abschalten. |

Die Spiegelhistorie benötigt zwei Puffer mit zusammen etwa 127 MiB bei 1080p
oder 506 MiB bei 4K zuzüglich Instanzen. Bei unzureichender Puffergröße
bleibt der Fragmentpfad verfügbar. Die bereits vorhandene gewichtete Auswahl lokaler
Lichter bleibt erhalten. Der neue Test in `tests/test_gi.cpp` prüft die Gewichtung,
Verdeckung und den Fall ohne Lichtbeitrag.

## Vulkan-Messung

Linux, NVIDIA GeForce GTX 1660 SUPER, 595.112.07, Release. Isolierte Room-2-Kopie aus
`projects/DemoProject` auf dem angegebenen Git-Stand. Galeriepfad bei 960 × 540,
EV 0,5, GI hoch mit Radiance Cascades, TAA, 2× MSAA und Raytracing-Spiegelungen.
Das ist ein Editor-Test mit fester Simulationszeit. Diese FPS beschreiben die gemessenen
Bildabstände des Editors, keine isolierte GPU-Zeit und keine Prognose für 1080p.

Je 480 Bilder nach 360 Aufwärmbildern. Die Zeitreihe liest während der Messung keine
Bilder aus. Die Aufzeichnung der Bildfolgen lief getrennt. Reihenfolge A–B–B–A.

| Lauf | FPS | Median ms | P95 ms |
|---|---:|---:|---:|
| A1 Referenz | 195,17 | 5,026 | 5,970 |
| B1 fünf Versuche | 188,44 | 5,195 | 7,787 |
| B2 fünf Versuche | 188,15 | 5,177 | 7,622 |
| A2 Referenz | 192,92 | 5,060 | 7,200 |

Die beiden synchronisierten Referenzaufnahmen und der Versuch starten bei Simulationsbild
379. Alle Aufnahmen verwenden dieselbe Kamerabahn und dieselbe Würfelbewegung.
Mittlerer absoluter RGB-Abstand auf der Skala 0 bis 255, jeweils 120 Bilder pro Phase:

| Phase | Referenz gegen Wiederholung | Referenz gegen fünf Versuche |
|---|---:|---:|
| Ruhe | 0,1022 | 0,1085 |
| Fahrt | 0,1001 | 0,0968 |
| Stopp | 0,0968 | 0,0813 |
| Bewegung | 0,1004 | 0,0867 |

Beim bewegten Würfel lag der größte Helligkeitsschritt in den 16×16-Testfeldern
auf der Wand bei 0,283 und 0,290 in den Referenzen sowie 0,254 im Versuch.
Für den Boden waren es 0,105 und 0,100 gegenüber 0,102. Einzelne Farbkanäle weichen
zwischen Referenz und Versuch um bis zu 18 Stufen ab. Die Aufnahmen sind nicht
pixelgleich. Teile der Testwand und des Bodens sind sehr dunkel. Zusätzliche
helle Flächen, gezielte Reflexionsszenen, DX11 und Einzelmessungen bleiben offen.
Das frühere Wandflimmern und der nachziehende schwarze Schatten gelten laut Nutzer
als behoben und dienen zur Regressionskontrolle.

## Kontrolle des neuen Standardbuilds

Die erste Kontrollreihe wurde wegen verschiedener Startbilder verworfen.
Die Wiederholung mit getrennten warmen Shader-Caches begann in allen vier Läufen
auf Simulationsbild 379. Gemessen wurde in der Reihenfolge Standard, Referenz,
Referenz, Standard.

| Build | FPS je Lauf | Mittel der zwei Läufe | P95 in ms je Lauf |
|---|---|---:|---|
| Referenz | 189,92 / 200,69 | 195,31 | 10,109 / 5,905 |
| Standard, alles aus | 195,06 / 196,07 | 195,57 | 9,603 / 7,512 |

Bei dieser Streuung ist weder ein Gewinn noch ein systematischer Verlust nachgewiesen.
Im Standardbild lagen die mittleren absoluten RGB-Abstände zur Referenz in den vier
Phasen bei 0,080 / 0,097 / 0,100 / 0,108. Der maximale Helligkeitsschritt in den
Testfeldern bei Objektbewegung betrug 0,333 an der Wand und 0,105 am Boden.
Der Wandwert liegt etwas über beiden Referenzläufen. Die Bildprüfung gilt daher
weiterhin nur für diesen Ausschnitt und ersetzt keine Abnahme auf beiden Backends.

Referenz, Standardbuild und kombinierter Versuch bestanden jeweils alle vier
CTest-Suiten. Die 13 Python-Tests des Webexports bestanden ebenfalls.

## Zweite Messreihe mit getrennter Spiegelhistorie

Bei der Vorbereitung der Strahlenliste wird jetzt nur noch die Instanzkennung
pro Pixel gelöscht. Diese Kennungen liegen zusammenhängend im Speicher.
So werden vier statt 16 Byte pro Pixel geschrieben. Ein ungültiger Eintrag
verhindert das Lesen alter Treffer. Die Präzision und der Speicherbedarf bleiben gleich.

Vulkan, Room 2, gleiche Einstellungen wie oben. Für die isolierten Varianten
wurden die betroffenen Übersetzungseinheiten im Release-Testbuild einzeln ersetzt.
GPU-Mediane in µs aus je 477 Zeitstempelsätzen nach dem Aufwärmen.
Die Liste ist Teil der Strahlverfolgung. Die letzte Spalte ist der Median der
pro Bild addierten Zeiten für Trace, Filter und Composite.

| Variante | Liste | Trace gesamt | Filter | Composite | Summe je Bild |
|---|---:|---:|---:|---:|---:|
| Referenz | 52,8 | 245,9 | 112,6 | 121,9 | 481,7 |
| Nur gepackter Filter | 52,8 | 218,5 | 124,1 | 122,9 | 467,0 |
| Nur Spiegelhistorie, bisher | 176,9 | 380,1 | 112,6 | 122,1 | 615,7 |
| Nur Spiegelhistorie, neu | 59,8 | 263,3 | 112,6 | 122,2 | 498,2 |
| Nur Reflexionsschatten | 52,8 | 256,0 | 112,6 | 122,0 | 491,6 |
| Nur Strahlursprung | 52,8 | 245,6 | 112,5 | 122,0 | 480,8 |
| Nur Pose | 52,8 | 245,8 | 112,6 | 122,4 | 481,4 |
| Alle fünf mit neuer Spiegelhistorie | 59,9 | 244,2 | 124,3 | 122,6 | 493,2 |

Die Spiegelhistorie spart gegenüber der ersten Implementierung rund 19 % der
gesamten Reflexionszeit. Gegenüber der Referenz bleibt ein Mehraufwand.
Der gepackte Filter allein erreichte in getrennten Messungen ohne GPU-Profilierung
194,89 / 197,19 / 197,32 FPS, die Referenz 185,27 / 199,47 / 190,33 FPS.
Die Streuung erlaubt keine Zusage höherer FPS.

### Bildfolgen und Stabilität

Je 480 Vulkan-Bilder ab Simulationsbild 379, mit Ruhe, Kamerafahrt, Stopp
und bewegtem Würfel. Bei EV 0,5 betrug der mittlere absolute RGB-Abstand
der Kombination zur Referenz je Phase 0,096 / 0,094 / 0,094 / 0,112 von 255.
Die beiden Versionen der Spiegelhistorie allein lagen 0,078 bis 0,087 auseinander.
In der Bewegungsphase stieg der maximale Helligkeitsschritt eines 16×16-Felds
an der Wand von 0,302 auf 0,349 und am Boden von 0,100 auf 0,105.
Der Ausschlag an der Wand bei Bild 393 war am gleichen Ort auch in der Referenz
vorhanden (0,242). Die Ursache der unterschiedlichen Höhe ist ungeklärt.

Zur Kontrolle der dunklen Bereiche wurde nur die feste Belichtung auf EV 3,5
geändert. Bei zwei Referenzen lag das Maximum an der Wand bei 0,626 / 0,689
und am Boden bei 1,788 / 1,831. Die Kombination erreichte 0,647 und 1,770.
Bei dieser Belichtung weichen einzelne Farbkanäle um bis zu 42 Stufen ab,
zwischen zwei Referenzen um bis zu 46. DX11, eine gezielte Spiegelszene,
große einfarbige Bodenflächen und höhere Auflösungen bleiben offen.

### Animierte Figuren

Nach den Bildaufnahmen wurde die CPU-Auswahl für das optionale Pose-Refit
auf wiederverwendete Speicherbereiche umgestellt. Die Instanzliste wird nur
bei Änderungen neu aufgebaut. Der Engine-Test prüft 1, 8, 8, 32 und wieder 1
bewegte Figur von 32 und die jeweilige Zahl der Skinning-Gruppen.
Room 2 hat dafür zu wenig animierte Geometrie. Ein GPU-Leistungstest mit
32 Figuren und die Prüfung außerhalb des Sichtfelds stehen aus.

### Abschließender FPS-Vergleich

Mit der letzten CPU-Änderung und allen fünf Experimenten wurden in der Reihenfolge
Versuch, Referenz, Referenz, Versuch 187,13 / 196,72 / 197,79 / 196,56 FPS gemessen.
Im Mittel lagen die Versuche mit 191,85 FPS rund 2,7 % unter den 197,26 FPS
der Referenz. Die Anforderung an die Bildrate ist damit nicht belegt.
Alle Schalter bleiben aus.

## BVH4-Refit für bewegte Instanzen

Die Umgebungsvariable `KROM_EXPERIMENT_BVH4_REFIT=1` vor dem Programmstart
setzen. Ohne sie bleibt die bisherige Konvertierung des binären Szenenbaums
in BVH4 aktiv. Die Option wird beim ersten Zugriff gelesen. Die übrigen
Rendering-Experimente sind dafür nicht erforderlich.

Nach einem Refit des binären Baums aktualisiert die CPU die Begrenzungen
der bestehenden BVH4-Knoten von den Blättern zur Wurzel. Ein Neuaufbau des
binären Baums verwirft die gespeicherte Struktur sofort, auch wenn in diesem
Bild kein GPU-Upload erfolgt. Die Grenzen für Verschiebungen, Baumkosten
und Anzahl der Refits sind unverändert. Der Upload umfasst weiter den ganzen
Szenenbaum. Der Shader und die Geometrie einzelner Modelle bleiben unverändert.
Eine andere Gruppierung kann die Reihenfolge der Tests und damit die Auswahl
bei exakt gleich weit entfernten Treffern beeinflussen.

### Messungen

Linux, Release, GTX 1660 SUPER. Die vier CTest-Suiten bestanden mit und ohne
Refit. Der Test `Wide TLAS: rotating instances and skipped uploads` in
`krom_tests --gi` prüft 1.000 rotierende, nicht gleichmäßig skalierte
Würfel über 260 Updates. Bei 16.448 Strahlen gab es jeweils 7.582 Treffer
und keine Abweichung vom binären Baum bei Trefferstatus, Instanz oder
Entfernung innerhalb der Testtoleranz. Der CPU-Aufruf `WideTlasNodes()`
dauerte über 256 Aktualisierungen im Mittel 42,83 µs ohne und 7,48 µs mit
Refit. Diese Zeiten umfassen weder den binären Baum noch den GPU-Upload.

Für Level 3 lief der Vulkan-Editor über `krom_editor_loading_tests --perf`
mit `KROM_PERF_PLAY=1`, 60 Aufwärmbildern und 300 Messbildern pro Durchgang.
In der isolierten DemoProject-Kopie startete StressSpawner für das Modellpaar
direkt im Modus SingleLoop (Taste 2). Jeder Lauf bestätigte 1.000 Objekte,
2.006 Entitäten und 2.002 Render-Proxies. Die fünf früheren Experimente waren
in allen Läufen aktiv. Nur der BVH4-Schalter wechselte.

| Reihenfolge | BVH4-Refit | FPS | Mittel in ms | Maximum in ms |
|---|---|---:|---:|---:|
| A1 | aus | 73,7 | 13,56 | 26,9 |
| B1 | an | 74,9 | 13,35 | 27,6 |
| B2 | an | 75,6 | 13,22 | 27,2 |
| A2 | aus | 75,2 | 13,30 | 29,3 |

Das Mittel der beiden FPS-Werte stieg von 74,45 auf 75,25. Die Bereiche
überschneiden sich. Die vier Läufe belegen keinen dauerhaften FPS-Gewinn.
Läufe mit fehlendem Skriptmodul und nur sechs Entitäten wurden verworfen.

Zwei zusätzliche Diagnose-Läufe mit Zeitmessung direkt in `WideTlasNodes()`
bestätigten bei 2.001 Instanzen die Wiederverwendung des Baums bei 290 von
300 Aktualisierungen. Der CPU-Aufwand sank von 109,69 auf 29,91 µs je Aufruf.
Diese Läufe mit zusätzlicher Instrumentierung sind von der FPS-Tabelle getrennt.

### Bildkontrolle

In Room 2 wurden je 480 Vulkan-Bilder ab Simulationsbild 379 bei EV 3,5 mit
GI, TAA, 2× MSAA und Raytracing-Spiegelungen ausgewertet. Der mittlere absolute
RGB-Abstand auf der Skala von 0 bis 255 lag bei 0,386 in Ruhe, 0,313 während
der Fahrt, 0,308 nach dem Stopp und 0,310 bei Würfelbewegung. Der maximale
Helligkeitsschritt in den 16×16-Testfeldern stieg an der Wand von 0,704 auf
0,707 und sank am Boden von 1,738 auf 1,706. Einzelne Farbkanäle wichen
zwischen den Läufen um bis zu 49 Stufen ab.

Die zweite Referenz ohne Refit erreichte 0,793 an der Wand und 1,823 am
Boden. Zwischen beiden Referenzen betrugen die mittleren RGB-Abstände
0,278 / 0,243 / 0,271 / 0,282 mit einem Spitzenwert von 50. Die höheren
mittleren Abstände beim Refit sind ungeklärt. Die Messung belegt weder
sichtbares Flimmern noch dessen Abwesenheit. Die Prüfung unter DX11,
synchronisierte Level-3-Bildfolgen und ein großer gleichmäßiger Boden
stehen aus. Das Refit bleibt standardmäßig deaktiviert.

## Vier Shader-Versuche für Level 3

Basis 79743f3. Jeder Versuch ist standardmäßig aus. Die Umgebungsvariable
vor dem Start auf `1` setzen. Die Shader-Kompilierung berücksichtigt die
gewählten Schalter im Cache-Schlüssel der betroffenen Quellen. Das gilt
für Vulkan und DX11. Die Messwerte stammen ausschließlich von Vulkan.

| Variable | Änderung |
|---|---|
| `KROM_OPT_GI_TRACE` | Bei einer einzelnen gerichteten Lichtquelle überspringt die GI-Trefferbeleuchtung die Suche nach lokalen Lichtern. Zufallsfolge und Schattenabfragen bleiben erhalten. |
| `KROM_OPT_CASCADES` | Bereits beendete Strahlen benötigen in der äußersten Radiance Cascade keinen leeren Listeneintrag. Der Akkumulationsschritt lädt RGB nur für Lichtbeiträge. Gewichte und innere Tiefenwerte bleiben erhalten. |
| `KROM_OPT_BVH_ACCESS` | Ein 32-Bit-Stackeintrag trägt bei 1 bis 31 Dreiecken und lokalem Startindex unter 2²⁶ direkt den Bereich. Größere Blätter und Indizes verwenden den bisherigen Knotenverweis. |
| `KROM_OPT_SURFACE_CACHE` | Resolve vergleicht den gepackten direkten Lichtwert und die Verdeckungshistorie mit den vorhandenen Daten. Es schreibt nur geänderte Werte und lässt die Position unberührt. |

Die Optimierung des BVH4-Stacks setzt die bisherige BLAS-Tiefengrenze
von 11 voraus. Bei einer Änderung dieser Grenze die Referenzkodierung prüfen.
Die Anzahl von Strahlen, die GI-Qualitätsstufe, Auflösung und MSAA blieben
für alle Varianten gleich.

### Funktionstests

`python tests/gi_shader_variants.py` erfordert DXC, spirv-val und wgpu-py.
Die Produktionsfunktionen wurden auf der GTX 1660 SUPER mit 160 Blattbereichen
einschließlich der Grenzwerte sowie 768 Lichtabfragen mit 0, 1 oder 4 Lichtquellen
verglichen. Die Ausgabe einschließlich Zufallszustand und Schattenabfragen war
bitgleich. Eine frühere Abkürzung für einzelne Punkt- und Spotlichter veränderte
die Rundung auf der NVIDIA-Karte und wurde vor der Abschlussmessung entfernt.

Bei 13 separat mit DXC kompilierten Varianten der Trace-, Accumulate- und
Resolve-Kernel war der SPIR-V-Code mit ausgeschalteten Schaltern bytegleich
mit 79743f3. Mit allen Schaltern und ohne sie bestanden jeweils die vier
CTest-Suiten. Die Windows-spezifischen WARP-Tests liefen auf Linux nicht.

### Level 3

Release, GTX 1660 SUPER, 1.000 rotierende Modelle im Modus SingleLoop,
2.006 Entitäten, 2.002 Render-Proxies. Die fünf früheren Experimente und das
BVH4-Refit waren in der Referenz und allen Versuchen aktiv. Das isoliert den
Effekt der vier neuen Schalter. Je 60 Aufwärmbilder und 300 Messbilder im
Editor mit `--perf` und `KROM_PERF_PLAY=1`. Für die GPU-Zeitmessungen wurde
`KROM_PERF_GPU_PASSES=1` gesetzt. Die GPU-Zeiten sind geglättete Endwerte
des Profilers in Millisekunden. Einzelne Diagnosewerte schwanken und erlauben
keine Aussage über garantierte Gewinne oder die tatsächlich übertragenen Bytes.

| Schalter | Gesamt | GI-Trace | Resolve | Cascades gesamt | SSR-Trace |
|---|---:|---:|---:|---:|---:|
| Referenz 1 | 12,829 | 1,604 | 0,398 | 3,520 | 0,864 |
| Lichtauswahl | 12,962 | 1,530 | 0,402 | 3,430 | 0,835 |
| Cascades | 13,164 | 1,616 | 0,401 | 3,593 | 0,877 |
| BVH | 13,168 | 1,646 | 0,408 | 3,618 | 0,881 |
| Surface Cache | 13,695 | 1,648 | 0,409 | 3,628 | 0,905 |
| Alle vier | 13,464 | 1,622 | 0,399 | 3,629 | 0,884 |
| Referenz 2 | 13,557 | 1,623 | 0,411 | 3,590 | 0,901 |
| Referenz 3 | 13,321 | 1,590 | 0,396 | 3,524 | 0,881 |

Auf Referenz 1 folgten Cascades, BVH, Surface Cache und Referenz 2.
Nach der Korrektur der Lichtauswahl wurden die beiden betroffenen Varianten
(Lichtauswahl und Kombination) sowie Referenz 3 gemessen.

Ohne Profiler ergaben Referenz, alle vier, alle vier und Referenz jeweils 76,7 / 76,5 / 76,5 / 76,1 FPS. Die Mittelwerte lagen bei 76,40 FPS für die Referenz und 76,50 FPS für die Kombination.

In einer zweiten Serie ohne Profiler liefen die Varianten zuerst in
Tabellenreihenfolge und dann rückwärts. Die Referenz erreichte vor, zwischen
und nach den beiden Durchgängen 76,3, 76,0 und 77,0 FPS.

| Variante | Hinlauf FPS | Rücklauf FPS | Mittel FPS |
|---|---:|---:|---:|
| Lichtauswahl | 77,0 | 76,7 | 76,85 |
| Cascades | 77,2 | 76,7 | 76,95 |
| BVH | 74,1 | 76,5 | 75,3 |
| Surface Cache | 76,9 | 76,9 | 76,9 |

Der erste BVH-Lauf fiel auf 74,1 FPS. Die zwei Stichproben je Variante reichen
für eine Freigabe ohne FPS-Verlust nicht aus. Der Effekt der Kombination
von +0,1 FPS liegt innerhalb der Schwankung der Referenzläufe.

### Vulkan-Bildfolgen

Room 2 mit heller Belichtung (EV 3,5), GI hoch, Radiance Cascades, TAA,
2× MSAA und Raytracing-Spiegelungen bei 960 × 540. Die ersten, asynchron
gestarteten Aufnahmen wurden verworfen. Alle folgenden Reihen beginnen
nach 360 Aufwärmbildern bei Simulationsbild 379. Jede der vier Phasen
umfasst 120 Bilder. Die ersten vier Spalten messen den mittleren absoluten
RGB-Abstand zum ersten Referenzlauf auf der Skala 0 bis 255. Die letzten
beiden zeigen den maximalen Helligkeitsschritt in einem 16×16-Testfeld
bei bewegtem Würfel, abseits des direkten Schattens.

| Variante | Ruhe | Fahrt | Stopp | Bewegung | Wand | Boden |
|---|---:|---:|---:|---:|---:|---:|
| Referenz 1 | – | – | – | – | 0,685 | 1,822 |
| Lichtauswahl | 0,339 | 0,316 | 0,283 | 0,325 | 0,624 | 1,764 |
| Cascades | 0,257 | 0,219 | 0,230 | 0,261 | 0,634 | 1,723 |
| BVH | 0,231 | 0,201 | 0,203 | 0,211 | 0,604 | 1,749 |
| Surface Cache | 0,221 | 0,224 | 0,243 | 0,238 | 0,674 | 1,757 |
| Alle vier | 0,421 | 0,383 | 0,410 | 0,462 | 0,565 | 1,695 |
| Referenz 2 | 0,342 | 0,322 | 0,381 | 0,439 | 0,589 | 1,772 |

Bei der Kombination liegt der mittlere RGB-Abstand in allen vier Phasen
über dem Abstand zwischen den Referenzen. Der größte Unterschied eines
einzelnen Kanals beträgt 50 Stufen gegenüber 52 zwischen den Referenzen.
Die maximalen Helligkeitsschritte an Wand und Boden bleiben unter denen
der ersten Referenz. Auch die Referenzen unterscheiden sich an der roten
Seitenwand und im Bereich des bewegten Würfels. Die Ursache des höheren
mittleren Abstands der Kombination ist offen.

Die Auswertung der 3.360 Bilder und die visuellen Stichproben liefern
keinen eindeutigen Hinweis auf erneutes Wandflimmern oder schwarze
Nachzieher. Beide Fehler waren laut Nutzer bereits behoben. Der Boden
in Room 2 ist strukturiert. Eine große gleichmäßige Bodenfläche, gezielte
Spiegelungstests, synchronisierte Level-3-Bildfolgen und der Vergleich
unter DX11 stehen aus. Alle vier Schalter bleiben standardmäßig aus.

## Drei Versuche mit Sichtbarkeitsstrahlen

Basis 19b51af. Alle drei Varianten sind standardmäßig aus. Jeweils die
Umgebungsvariable vor dem Editorstart auf `1` setzen. Es gibt keine neuen
Puffer und keine Übernahme von Lichtwerten aus vorigen Bildern.

| Schalter | Was eingespart wird | Wann der volle Test nötig bleibt |
|---|---|---|
| `KROM_OPT_REUSE_DIRECT` | Bei mehreren blockierten Versatzpunkten derselben Zelle wird das direkte Licht am gemeinsamen Ausgangspunkt nur einmal berechnet. | Die Sichtbarkeit jedes Versatzes wird immer getestet. Freie Punkte erhalten weiterhin eigene Lichtabfragen. |
| `KROM_OPT_SUN_BLOCKER` | Ein Sonnenstrahl testet zuerst das letzte undurchsichtige Trefferdreieck derselben Zelle. Ein Treffer spart den BVH-Durchlauf. | Bei einem Fehltreffer folgt die normale Suche. Die Kurzstreckentests zur Wandprüfung befüllen den Zwischenspeicher nie. |
| `KROM_OPT_SKIP_SKY` | Screen Probes überspringen nach einem Nahbereichsfehltreffer die weitere Himmelsabfrage, wenn lokale Proben vollständig abdecken oder alle globalen Lichtkanäle null sind. | Auch ein kleiner positiver Restanteil benötigt bei vorhandener Himmelsbeleuchtung die bisherige Abfrage. Radiance Cascades verwenden diesen Pfad nicht. |

### Kontrollierte GPU-Tests

`python tests/gi_ray_queries.py` benötigt DXC, spirv-val und wgpu-py.
Der Test vergleicht die Shader mit und ohne Schalter. Für die Zelle und den
Himmel werden gezielt vorgegebene Eingaben mit gezählten Aufrufen verwendet.
Der Schattentest durchläuft einen echten zweistufigen BVH mit einem Dreieck.
Die Verteilungen sind synthetisch und erlauben keine Hochrechnung auf eine Szene.

| Test | Fälle | Zähler | Aus | Ein |
|---|---:|---|---:|---:|
| Versatzpunkte | 20 | Berechnungen des direkten Lichts | 72 | 54 |
| Sonnenstrahlen | 16 | Besuchte BVH-Knoten | 128 | 94 |
| Himmel | 32 | Zusätzliche Sichtbarkeitsstrahlen | 16 | 4 |

### Level 3 mit Radiance Cascades

GTX 1660 SUPER, Vulkan Release, 1.000 rotierende Modelle, 2.006 Entitäten.
Wie im vorigen Versuch waren die fünf Desktop-Experimente und BVH4-Refit
aktiv. Die vier vorherigen Shader-Versuche waren aus. Der Editor lief in
Play mit jeweils 60 Aufwärm- und 300 Messbildern. Reihenfolge von oben
nach unten und zurück, zusätzliche Referenz in der Mitte. Die FPS stammen
aus Läufen ohne GPU-Profiler. Die letzte Spalte enthält den geglätteten
Endwert eines separaten Profilerlaufs für SurfaceCacheResolve.

| Schalter | FPS je Lauf | Ø FPS | Resolve in ms |
|---|---|---:|---:|
| Referenz | 73,4 / 76,7 / 77,1 | 75,73 | 0,404 |
| Direktes Licht | 74,4 / 76,8 | 75,60 | 0,384 |
| Schattenwerfer | 72,8 / 73,7 | 73,25 | 0,394 |
| Himmel (inaktiv) | 73,8 / 73,8 | 73,80 | – |
| Alle drei | 77,1 / 74,6 | 75,85 | 0,393 |

### Level 3 mit Screen Probes

Die separate Testkopie verwendet 3 m GI-Reichweite, ausgeschaltetes IBL
und schwarzes Umgebungslicht. Damit lassen sich zusätzliche Himmelsstrahlen
gezielt vermeiden. Beide Seiten der Messung verwenden diese Einstellungen.
Die Szene ist ausschließlich mit ihrer eigenen Referenz vergleichbar.

| Schalter | FPS je Lauf | Ø FPS | Gather Trace in ms |
|---|---|---:|---:|
| Referenz | 81,0 / 83,8 | 82,40 | 1,093 |
| Himmel | 85,6 / 88,6 | 87,10 | 0,625 |

### Bildfolgen mit aktiver GI

Room 2, 960 × 540, 2× MSAA, TAA, hohe GI-Qualität und Raytracing-Reflexionen.
Je 120 Bilder mit ruhender Kamera, langsamer Fahrt, nach dem Stopp und mit
bewegtem Würfel. Pro Szene beziehen sich alle mittleren absoluten RGB-Abstände
auf die erste Referenz (Skala 0 bis 255). Wand und Boden geben den größten
Helligkeitsschritt in den 16×16-Testfeldern bei Würfelbewegung an.

| Szene und Variante | Ruhe | Fahrt | Stopp | Bewegung | Wand | Boden |
|---|---:|---:|---:|---:|---:|---:|
| Cascades · Referenz 1 | – | – | – | – | 0,650 | 1,822 |
| Cascades · Direktes Licht | 0,272 | 0,299 | 0,234 | 0,252 | 0,721 | 1,770 |
| Cascades · Schattenwerfer | 0,203 | 0,183 | 0,219 | 0,277 | 0,697 | 1,780 |
| Cascades · Alle drei | 0,289 | 0,350 | 0,289 | 0,289 | 0,613 | 1,809 |
| Cascades · Referenz 2 | 0,346 | 0,372 | 0,313 | 0,344 | 0,642 | 1,729 |
| Screen Probes · Referenz 1 | – | – | – | – | 0,085 | 1,186 |
| Screen Probes · Himmel | 0,453 | 0,414 | 0,330 | 0,316 | 0,085 | 1,199 |
| Screen Probes · Referenz 2 | 0,164 | 0,160 | 0,165 | 0,164 | 0,100 | 1,198 |
| Screen Probes · Himmel 2 | 0,185 | 0,180 | 0,153 | 0,148 | 0,121 | 1,193 |
| Weißer Boden · Referenz 1 | – | – | – | – | 0,655 | 3,008 |
| Weißer Boden · Alle drei | 0,346 | 0,287 | 0,241 | 0,349 | 0,633 | 3,008 |
| Weißer Boden · Referenz 2 | 0,382 | 0,334 | 0,320 | 0,356 | 0,529 | 3,212 |

### Bewertung

Die zwölf synchronisierten Reihen umfassen 5.760 Bilder ab Simulationsbild
379. Vorläufe mit abweichendem Start wurden verworfen. In der Variante
mit einfarbigem Boden erhielt die Fläche „Steine Boden Aussen“ dasselbe
weiße Material wie die Wand. Sonst entsprechen die Einstellungen der
Cascades-Reihe. Bei beiden Bodenmaterialien waren die mittleren Abstände
der Kombination kleiner als zwischen den Referenzen. Bei den Einzeltests
stiegen die maximalen Helligkeitsschritte an der Wand leicht an.
Die Bildfolgen und Stichproben zeigen keine eindeutige Rückkehr des laut
Nutzer behobenen Wandflimmerns oder der schwarzen Nachzieher.

Die Screen-Probes-Messung mit schwarzem Umgebungslicht ergab +4,7 FPS
(+5,7 %). Die GPU-Zeit des Trace-Passes sank im separaten Profilervergleich
um 0,468 ms. Die erste Referenz hatte ein einzelnes Bild mit 77,2 ms.
Beide optimierten Läufe waren schneller als beide Referenzen. In Room 2
blieb der rechte rote Wandbereich allerdings dunkler. Im Ausschnitt
x = 860 bis 913, y = 170 bis 259 lag der mittlere Rotwert der ersten
120 Bilder bei 63,74 und 64,33 in den Referenzen sowie 49,50 und 59,54
mit dem Schalter. Der Unterschied variiert zwischen Läufen. Die Ursache
bleibt offen. Die dunklen Schattenflächen sind in dieser Szene ohne
Umgebungslicht schon in der Referenz vorhanden.

In Level 3 mit Cascades liegt der Unterschied von +0,12 FPS für die
Kombination innerhalb der Messschwankung. Der Schattenwerfer allein
lag unter dem Referenzmittel. Alle drei Varianten bleiben aus. Die
DX11-Vergleiche, gezielte Spiegelungstests und Bildfolgen in Level 3
stehen aus. Es gibt keine Messung der tatsächlichen Speicherbandbreite.

Auf der GTX 1660 SUPER und unter Software-Vulkan stimmten die Ausgaben
aller 68 kontrollierten Fälle bitweise überein. Mit allen drei Schaltern
und ohne sie bestanden jeweils vier CTest-Suiten. Windows-WARP-Tests
waren unter Linux nicht verfügbar. Zwölf mit DXC kompilierte und mit
spirv-val geprüfte Shader-Varianten waren bei deaktivierten Schaltern
bytegleich zur Basis.

## Adaptive Strahlenrate und Speicherzugriffe auf Dreiecke

Basis 68d649b. Beide Schalter sind standardmäßig aus und werden bei Bedarf
vor dem Start auf `1` gesetzt.

- `KROM_OPT_RC_STABLE` erweitert die vorhandene Viertelrate der Radiance
  Cascades auf stabile, nahezu ebene Empfänger mit 96 bis 127 Bildpunkten.
  Voraussetzung sind mindestens 24 stabile Bilder, ein quadrierter Betrag
  der mittleren Normale ab 0,98, geringe Änderungen von Schwerpunkt,
  Abdeckung und Normale sowie ein Verlauf mit `rcDecay > 0,82`.
  Die Rotation der 8×4-Blöcke bleibt erhalten. Bei einem Wechsel der
  Zelle oder Verlust der Historie steht sofort die volle Rate bereit.
  Für andere Flächen bleibt die bisherige Logik aktiv. Das Verfahren
  erkennt Änderungen am Empfänger, keine entfernten bewegten Schattenwerfer.
- `KROM_OPT_BVH_TRIANGLE` hält im GI- und Cascades-Trace die Eckpunkte des
  bisher nächsten Treffers bis zur Normalenberechnung bereit. Bei gleicher
  Entfernung gewinnt wie zuvor der letzte gültige Treffer. Die Zahl der
  statischen Zugriffsstellen auf den Dreieckspuffer im geprüften SPIR-V
  sinkt in RC_TRACE von 3 auf 2 und in SC_KERNEL_TRACE von 8 auf 6.
  Die zusätzlichen Werte können Register belegen. Cache-Effekte und
  tatsächlich übertragene Bytes wurden nicht gemessen.

### Level 3 auf der GTX 1660 SUPER

Vulkan Release, Play mit 1.000 rotierenden Modellen und 2.006 Entitäten.
Die fünf Desktop-Experimente und BVH4-Refit waren wie bei den vorherigen
Tests aktiv. Die sieben vorherigen Shader-Schalter blieben aus.
Je 60 Aufwärm- und 300 Messbilder. Die FPS-Läufe folgten der Tabellenfolge
und dann der umgekehrten Reihenfolge mit zusätzlicher Referenz in der Mitte.
Die GPU-Zeiten in ms sind geglättete Endwerte separater Profilerläufe.

| Variante | FPS je Lauf | Ø FPS | GI-Trace | Cascades-Strahlen | GPU gesamt |
|---|---|---:|---:|---:|---:|
| Referenz | 75,0 / 74,5 / 76,8 | 75,43 | 1,555 | 1,788 | 12,471 |
| Adaptive Rate | 73,9 / 74,9 | 74,40 | 1,574 | 1,837 | 13,225 |
| BVH-Dreieck | 76,6 / 73,9 | 75,25 | 1,559 | 1,829 | 12,390 |
| Beide | 74,4 / 75,0 | 74,70 | 1,567 | 1,878 | 13,224 |

### Strahlen pro Stichprobe

`KROM_PERF_RC_COUNTS=1` im Editor-Test mit `--perf` fordert an den
Bildern 120, 181, 242 und 303 eine separate GPU-Kopie an. Das Auslesen
beeinflusst die Laufzeit. Diese Durchläufe sind von der FPS-Auswertung
ausgeschlossen. Die Zähler umfassen die Hemisphärenstrahlen und die
gezielt auf Lichtquellen gerichteten Strahlen der Radiance Cascades.

| Variante | Hemisphäre pro Bild | Ø Hemisphäre | Ø gezielt |
|---|---|---:|---:|
| Referenz | 49969 / 42704 / 40261 / 42939 | 43968,2 | 22987,2 |
| Adaptive Rate | 41574 / 50528 / 40331 / 42801 | 43808,5 | 22966,2 |
| Beide | 42196 / 41979 / 48717 / 43802 | 44173,5 | 23256,2 |

### Bildvergleich

Room 2 bei 960 × 540 mit GI hoch, 2× MSAA, TAA und Raytracing-Reflexionen.
Für den gleichmäßigen Boden erhält die Fläche „Steine Boden Aussen“ das
weiße Wandmaterial. Jeder Lauf startet bei Simulationsbild 379 nach
360 Aufwärmbildern. Die vier Phasen umfassen je 120 Bilder. Angegeben
sind mittlere absolute RGB-Abstände zur ersten Referenz auf der Skala
0 bis 255. Die letzten Spalten zeigen die größten Helligkeitsschritte
in 16×16-Testfeldern bei bewegtem Würfel.

| Boden und Variante | Ruhe | Fahrt | Stopp | Bewegung | Wand | Boden |
|---|---:|---:|---:|---:|---:|---:|
| Weiß · Referenz | – | – | – | – | 0,543 | 3,005 |
| Weiß · Adaptive Rate | 0,511 | 0,465 | 0,396 | 0,398 | 0,509 | 3,060 |
| Weiß · BVH-Dreieck | 0,250 | 0,266 | 0,297 | 0,343 | 0,566 | 3,096 |
| Weiß · Beide | 0,359 | 0,350 | 0,309 | 0,360 | 0,585 | 2,993 |
| Weiß · Referenz 2 | 0,399 | 0,382 | 0,343 | 0,336 | 0,587 | 3,108 |
| Stein · Referenz | – | – | – | – | 0,635 | 1,859 |
| Stein · Beide | 0,258 | 0,233 | 0,216 | 0,246 | 0,697 | 1,729 |
| Stein · Referenz 2 | 0,338 | 0,293 | 0,320 | 0,342 | 0,672 | 1,751 |

### Bewertung der beiden Varianten

Die adaptive Variante sendete in den vier Stichproben durchschnittlich
0,36 % weniger Hemisphärenstrahlen. Mit beiden Schaltern waren es 0,47 %
mehr als in der Referenz. Die Streuung zwischen Bildern der bewegten Szene
überwiegt diese Unterschiede. Die Zähler meldeten keine Überläufe. Die
Kombination lag im FPS-Test 0,73 FPS unter dem Referenzmittel. Beide
Varianten bleiben deaktiviert.

`python tests/gi_adaptive_queries.py` prüft die Ratenwahl in 14 Situationen
und 256 Strahlen mit nahen, fernen, gleich weit entfernten und fehlenden
Treffern. Auf der NVIDIA-Karte und unter Software-Vulkan bestanden alle
Fälle. Die BVH-Trefferdaten einschließlich Normalen waren bitgleich.
13 mit DXC kompilierte und mit spirv-val validierte Varianten ergaben
bei ausgeschalteten Schaltern denselben SPIR-V-Code wie die Basis. Die
vier CTest-Suiten bestanden mit beiden Schaltern und ohne sie.

Die Auswertung von 3.840 synchronisierten Vulkan-Bildern und die visuellen
Stichproben lieferten keinen eindeutigen Hinweis auf erneutes Wandflimmern
oder schwarze Nachzieher. Beide waren laut Nutzer bereits behoben. Mit
adaptiver Rate allein lagen die mittleren RGB-Abstände beim weißen Boden
in allen Phasen über dem Abstand zwischen den Referenzen. Mit beiden
Schaltern lag der maximale Helligkeitsschritt an der Wand beim Steinboden
leicht über beiden Referenzen. Die Ursache ist offen. Die frühere Abdunklung
an der roten Wand bei Screen Probes ist ein eigener, hier deaktivierter
Versuch. Die DX11-Prüfung, gezielte Spiegelungstests und synchronisierte
Bildfolgen in Level 3 fehlen weiterhin.

### Auflösungstest für Level 3

`KROM_PERF_GAME_HEIGHT` unterstützt 540, 720 und 1080 im Testprogramm
`krom_editor_loading_tests --perf`. Die Einstellung fixiert die Spielansicht
auf 16:9 und blendet die Szenenansicht aus. Die tatsächlichen Zielgrößen
stehen im Log unter `PERF targets`. Beide neuen Optimierungen waren aus.
Kamera, StressSpawner mit 1.000 Modellen, Qualitätsstufe und Editorfenster
blieben gleich. Für jede Größe gab es zwei Durchläufe ohne Profiler in
umgekehrter Reihenfolge und einen separaten GPU-Profilerlauf.

| Spielansicht | FPS je Lauf | Ø FPS | Ø Bildzeit in ms | GPU in ms | Cascades | Opaque | GI-Trace | SSR-Trace |
|---|---|---:|---:|---:|---:|---:|---:|---:|
| 960x540 | 97,9 / 96,4 | 97,15 | 10,30 | 9,943 | 2,785 | 1,928 | 1,533 | 0,496 |
| 1280x720 | 76,6 / 73,2 | 74,90 | 13,36 | 13,170 | 3,555 | 2,754 | 1,578 | 0,835 |
| 1920x1080 | 43,7 / 44,8 | 44,25 | 22,60 | 23,981 | 5,799 | 4,944 | 2,832 | 1,901 |

Bei 720p und 1080p lag die GPU-Auslastung laut nvidia-smi im Median bei
97 bzw. 99 Prozent in beiden Messungen. Ausgewertet wurde ein mittlerer
Ausschnitt aus den letzten 300 Bildern anhand von Logzeit und Bildzeit.
Die Zuordnung ist näherungsweise. Der GPU-Profiler lief in anderen
Durchgängen als die FPS-Messung, daher kann der geglättete GPU-Wert
auch über der mittleren Bildzeit liegen. Mehr Pixel erhöhen die Kosten
der Cascades, der undurchsichtigen Oberflächen und der Reflexionen.
Das spricht für ein GPU-Limit dieser Konfiguration. Weder eine
ausgereizte Speicherbandbreite noch eine absolute Leistungsgrenze des
Renderers sind damit belegt.

### Vergleich der Beleuchtungsverfahren

Alle Messungen verwenden dieselbe Testkopie von Level 3 mit 1.000 bewegten
Modellen, einer Lichtkomponente, GI hoch und 10 m Strahlenreichweite.
Die ersten beiden Zeilen je Auflösung vergleichen die Renderpfade in
der Reihenfolge Forward+, Forward, Forward, Forward+. Nur für den
klassischen Pfad wird im Testprogramm `KROM_PERF_PLAIN_FORWARD=1` gesetzt.
Der Editor verwendet standardmäßig Forward+ mit CPU-Kacheleinteilung.
In der dritten Zeile ändert sich gegenüber Forward+ nur die Einstellung
`giGather` von `cascades` auf `screen_probes`. Diese Durchläufe folgten
auf die Forward-Vergleiche. Keine der neuen Shader-Optionen war aktiv.

| Höhe | Renderpfad | GI | FPS je Lauf | Ø FPS | Opaque in ms | GI-Auswertung in ms | GPU gesamt in ms |
|---|---|---|---|---:|---:|---:|---:|
| 720p | Forward+ | Cascades | 76,1 / 76,4 | 76,25 | 2,817 | 4,095 | 13,264 |
| 720p | Forward | Cascades | 77,1 / 73,9 | 75,50 | 2,832 | 4,079 | 13,261 |
| 720p | Forward+ | Screen Probes | 80,2 / 78,5 | 79,35 | 2,229 | 3,439 | 12,070 |
| 1080p | Forward+ | Cascades | 43,5 / 44,7 | 44,10 | 4,933 | 6,621 | 23,461 |
| 1080p | Forward | Cascades | 44,2 / 43,8 | 44,00 | 5,147 | 6,401 | 22,607 |
| 1080p | Forward+ | Screen Probes | 41,4 / 42,1 | 41,75 | 4,803 | 7,277 | 23,264 |

Die Spalte GI-Auswertung umfasst bei Cascades den Hauptpass einschließlich
seiner Unterpässe sowie beide Weichzeichner und die Hochskalierung. Bei
Screen Probes ist es SurfaceCacheApply. Die gemeinsame Berechnung des
Surface Cache ist in beiden Fällen nur in der Gesamtzeit enthalten.
Ein Szenenvergleich mit nur einem gerichteten Licht lässt keine Aussage
über den Nutzen von Forward+ mit vielen lokalen Lichtquellen zu. Der
klassische Forward-Pfad hat außerdem keine gleichwertige Unterstützung
für raytracende Punkt- und Spotlichtschatten.

Der Wechsel zu klassischem Forward brachte in dieser Szene keinen messbaren
Vorteil. Bei 720p lieferten Screen Probes im Mittel 3,10 FPS mehr als
Radiance Cascades, bei 1080p 2,35 FPS weniger. Eine zusätzliche Folge
mit 480 Bildern in Room 2 zeigte sichtbare Unterschiede in der indirekten
Beleuchtung am Würfel und am Übergang von Wand und Boden. Der maximale
Helligkeitsschritt im weißen Bodentestfeld stieg mit Screen Probes auf
4,33 gegenüber 3,01 und 3,11 in den Cascades-Referenzen. An der Wand sank
er auf 0,25. Das ist keine Freigabe für einen Wechsel des GI-Verfahrens.

Bei 1080p entfielen im profilierten Forward+-Durchlauf mit Cascades
10,76 von 23,46 ms auf Surface Cache, Cascades, deren Filterung und
Fernschatten. Die Reflexionspässe belegten weitere 3,36 ms. Unterpässe
wurden nicht doppelt gezählt. Diese Werte zeigen, wo ein Vergleich mit
einer anderen Engine ansetzen sollte. Sie sagen nicht vorher, wie viel
Zeit ein anderer Algorithmus bei vergleichbarer Bildqualität spart.

### Release-Laufzeit ohne Editor

Separater Linux-Vulkan-Test mit der Release-Laufzeit für DemoProject
und einer Kopie der Projektdaten. Der temporäre Startcode instrumentiert
die normale Spielschleife. Kein verpackter Windows-Export. Unsichtbares
Fenster, unbegrenzte Bildrate, Ton aus, Level 3 als sechste Szene,
1.000 bewegte Modelle im SingleLoop. Nach Ende der Shader-Kompilierung
jeweils 120 Aufwärmbilder und 300 Messbilder. Je Größe lief GI in der
Reihenfolge an, aus, aus, an. Ausschließlich giEnabled wurde zwischen
den Durchgängen derselben Auflösung geändert. Die Reflexionen blieben
aktiv. Die beiden neuen Shader-Schalter waren aus.

| Höhe | GI | FPS je Lauf | Ø FPS | Ø Bildzeit in ms |
|---|---|---|---:|---:|
| 720p | Cascades | 75,89 / 76,11 | 76,00 | 13,16 |
| 720p | aus | 152,35 / 160,67 | 156,51 | 6,39 |
| 1080p | Cascades | 44,98 / 44,82 | 44,90 | 22,27 |
| 1080p | aus | 90,05 / 87,87 | 88,96 | 11,24 |

Das Abschalten der GI dient der Kostentrennung. Es verändert die
Beleuchtung und ist keine Optimierung bei gleicher Bildqualität.
Der Vergleich gilt innerhalb dieser KROM-Testkopie. Für einen direkten
Vergleich mit Godot fehlen interne Auflösung, identische GI- und
Reflexionseinstellungen und ein entsprechender Messlauf auf demselben
Rechner.

## Wiederholen

1. `krom_editor_loading_tests` für Vulkan und auf Windows zusätzlich
   `krom_editor_loading_tests_dx11` bauen.
2. `python tests/prepare_room_gallery.py projects/DemoProject out/room-source` ausführen.
   Für diese Desktop-Reihe im erzeugten `krom-project.json` unter `settings.rendering`
   die Werte `ssrRayTraced=true`, `msaaSamples=2` und `postAA="taa"` wählen.
3. `python tests/capture_gallery.py out/videos --bin BUILD/bin --room out/room-source --fixed-60hz --backend vulkan`.
   Für Zeitmessungen mit anderem Ausgabeordner und `--timing-only` wiederholen.
   Für eine Wiederholung mit warmem Cache
   `--cache VERZEICHNIS_DER_ERSTEN_AUFNAHME` aus demselben Build verwenden.
   Vor der Aufnahme wird der Würfel kurz bewegt, damit auch der Shader für
   Bewegungsvektoren vor dem GI-Reset geladen ist. Abgebrochene Reihen verwerfen.
4. `python tests/compare_rendering.py A/room-vulkan B/room-vulkan` vergleicht Bildfolgen.
   Für Zeitreihen `--timing` ergänzen. Simulationsstart, Kamerapfad und Einstellungen
   abgleichen. `tests/gallery_stability.py` und `tests/gallery_room_tiles.py` messen
   lokale Schwankungen. `tests/gallery_review.py` erzeugt einen visuellen Vergleich.
   Bei wechselnder Aufwärmdauer die Reihen erneut aufnehmen.

Für GPU-Messungen die Umgebungsvariable `KROM_PERF_GPU_PASSES=1` beim
Aufruf mit `--timing-only` setzen. Dann `python tests/gallery_gpu_passes.py
A/room-vulkan B/room-vulkan` ausführen. Die GPU liefert Zeitstempel verzögert.
Das Skript verwendet nur vorliegende Messwerte und gibt je Pass die Anzahl,
den Median und das 95. Perzentil in Millisekunden aus. Für den FPS-Vergleich
die Umgebungsvariable entfernen und getrennt messen.

## WebGPU

`KROM_WEB_LIGHTING` als Umgebungsvariable beim Webexport oder als CMake-Cachewert
beim direkten Build wählen. A ist der Standard, B beendet die Schattenabfrage am
ersten zulässigen Blocker, C spart Arbeit für leere Gruppen und unnötige Reduktionen,
D kombiniert B und C. Die Anzahl gestarteter Gruppen bleibt unverändert.
`python tests/webgpu_lighting_variants.py` benötigt wgpu-py und CMake. Der Test
verglich die Trefferentscheidung, die Verknüpfungen und sechs Beleuchtungsstufen
für fünf synthetische Meshgrößen auf der NVIDIA-Karte. Die Puffer waren bitgleich.

Chrome 158, Turing, WebGPU-Zeitstempel. Median in µs pro Dispatch, 20 Messungen
mit je 20 Dispatches nach vier Aufwärmrunden, wechselnde Reihenfolge.

| Synthetischer Fall | A | B | C | D |
|---|---:|---:|---:|---:|
| 32.768 Strahlen, erster Blocker im Blatt mit 64 Dreiecken | 74,54 | 18,36 | 74,48 | 18,28 |
| Freie Strahlen | 74,62 | 75,27 | 74,38 | 75,62 |
| propagateLight mit Gruppengrößen wie Room 2 | 20,99 | 21,01 | 20,81 | 20,86 |

Der frühe Abbruch kostet in der freien Szene Zeit. Für C ist der gemessene Vorteil
bei der Weitergabe klein. Die Kosten der gesamten Lichtberechnung, Webexport,
480 Browserbilder je Variante und Browser-FPS sind offen. Die ältere Web-Dokumentation
nennt Unterschiede an Decke, Rampe und Würfelschattenkontur sowie einen fehlenden
Partikelemitter. Diese Angaben wurden in diesem Versuch nicht erneut überprüft.
