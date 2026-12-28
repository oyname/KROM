# Parallele Vorbereitung der Radiance Cascades

Der Vergleich basiert auf Commit `09d8d90` aus PR #185. Alle drei Optionen
sind standardmäßig aus und werden vor dem Prozessstart gesetzt.

| Umgebungsvariable | Wirkung bei Wert 1 |
|---|---|
| `KROM_OPT_RC_BATCH` | ClearBins und Accumulate verarbeiten je vier Kaskaden mit einem gemeinsamen Dispatch. |
| `KROM_OPT_RC_OVERLAP` | Vulkan synchronisiert unabhängige Sonden- und Emitter-Schritte gemeinsam. Bei abgeschaltetem Batching gilt das auch für die vier ClearBins- bzw. Accumulate-Aufrufe. |
| `KROM_OPT_BVH_PREPARE` | Ab 512 Instanzen bereiten zwei Jobs die geänderten BVH-Daten vor, wenn mindestens zwei Worker verfügbar sind. Der Upload bleibt auf dem Renderthread. |

## Abhängigkeiten

Jede Sonde belegt ein Vielfaches von 64 Richtungen. Der gemeinsame
Dispatch mit der Standardgröße ordnet jeder Gruppe genau eine Kaskade zu. Bei voller Belegung
sind es 57 344 Gruppen. Bei indirekter Ausführung zählt der Shader nur die
aktiven Gruppen. Der direkte Ersatzpfad verwirft überzählige Threads.
Die Speicheradressen, Strahlenzahl, zeitliche Gewichtung und Auflösung bleiben
erhalten. Reduce und Merge laufen von außen nach innen in ihrer bisherigen
Reihenfolge.

Nach Clear bearbeiten die Sondenschritte und die Emitterauswahl getrennte
Bereiche von gWork. Eine Barriere beendet jedes Paar. Chain und Trace warten
auf die vollständigen Daten. Vulkan erlaubt die Überlappung auf derselben
Queue. Die tatsächlich gleichzeitige Ausführung hängt vom Treiber ab.
Die dedizierte Compute-Queue ist hier ungenutzt. Für eine Aufteilung der
GI auf mehrere Queues fehlen im aktuellen Pfad die Übergaben der exklusiven
Puffer und die Möglichkeit, die Grafik-Queue nach einem Submit im selben
Frame erneut aufzuzeichnen.

## Prüfung

Mit `tests/capture_gallery.py` und `--room` dieselbe Room-2-Kopie mit
`--fixed-60hz` einmal ohne und einmal mit den Schaltern aufzeichnen.
Die Bildfolgen mit `tests/compare_rendering.py` vergleichen. Für die
Wand- und Bodenmessung in `tests/gallery_stability.py` muss die angegebene
Kamera mit der Spielkamera übereinstimmen. Die Vergleichsläufe nutzen die
ursprüngliche Room-2-Kameraposition zur Projektion der Messfelder.

Für Zeitmessungen zusätzlich `KROM_PERF_GPU_PASSES=1` und `--timing-only`
verwenden. `tests/gallery_gpu_passes.py` summiert die GI-Pässe je Bild
ohne doppelte Zählung der Detailmessungen. `tests/gi_cascade_batches.py`
prüft mit DXC, spirv-val und wgpu die indirekten Argumente sowie die
Zuordnung bei leeren, teilweise belegten, vollen und überbelegten Kaskaden.
Der Engine-Test mit 1024 Instanzen vergleicht die seriellen und parallelen
GPU-Puffer bei Neuaufbau und Refit byteweise.

## Messung auf der GTX 1660 SUPER

Linux, Vulkan, Room 2 mit rechteckigem Flächenlicht, Strahl-Schatten,
960 × 540 Pixel, Schattenkarten mit 512 Pixeln Kantenlänge, GI Hoch,
Radiance Cascades, schneller Modus aus. Je drei Zeitläufe mit 480 Bildern
und 477 GPU-Zeitstempelsätzen nach 360 Aufwärmbildern. Die Werte sind
die Mediane der drei jeweiligen Laufstatistiken in Millisekunden.

| Messwert | #185 | Mit Schaltern |
|---|---:|---:|
| GI gesamt, Median | 1,618 | 1,557 |
| GI gesamt, P95 | 2,027 | 1,925 |
| Radiance Cascades vor Filterung, Median | 0,976 | 0,912 |
| Davon Accumulate, Median | 0,157 | 0,136 |

Die kleine Szene erreicht die Schwelle für die parallele BVH-Vorbereitung
nicht. Die Messung belegt daher nur die Wirkung der GPU-Änderungen in
dieser Szene. Die Laufzeiten der übrigen Pässe schwanken.

Die 480 synchronisierten Bilder je Variante umfassen Ruhe, Kamerafahrt,
Stopp und einen bewegten Würfel. In diesen vier Abschnitten betrug die
mittlere absolute RGB-Abweichung zu #185 rund 0,17 / 0,18 / 0,15 / 0,16
auf einer Skala von 0 bis 255. Auch zwei Referenzläufe unterschieden sich
um 0,20 / 0,23 / 0,29 / 0,24. Der dunkle Boden schwankt leicht.
Im untersuchten Bodenausschnitt betrug der größte Sprung zwischen
aufeinanderfolgenden Bildern in Ruhe und nach dem Stopp jeweils eine Stufe.
Im Bereich der weichen Schattenkante waren bereits in #185 einzelne
Sprünge bis 78 Stufen messbar, ebenso im Versuch. Diese Schwankungen
bleiben offen. Die drei Versuchsschalter bleiben aus. Die Bildprüfung
unter DirectX 11, bei höheren Auflösungen und in größeren Szenen steht aus.

## Threadgruppengrößen

Die Optionen gelten ab Prozessstart. Ohne Angabe oder bei unbekannten
Werten gilt die bisherige Gruppengröße. Die Shader und die direkten sowie
indirekten Dispatches verwenden dieselbe Einstellung.

| Variable | Standard | Weitere Werte | Rechenschritt |
|---|---|---|---|
| `KROM_RC_PROBE_THREADS` | `8x8` | `8x4`, `16x8` | Mark, Count |
| `KROM_RC_TRACE_THREADS` | `8x8` | `8x4`, `8x16` | Trace inklusive Opaque und MSAA |
| `KROM_RC_BIN_THREADS` | `64` | `32`, `128`, `256` | ClearBins, Accumulate |
| `KROM_RC_SELECT_THREADS` | `1` | `64` | Auswahl der Emitterklassen |

Bei 32 Threads verteilt der Dispatch die Arbeit auf zwei Zeilen, damit
die X-Dimension auch bei vollem Pool unter 65 536 Gruppen bleibt. Bei 256
Threads kann eine Gruppe zwei Kaskaden abdecken. Jeder Thread bestimmt
seine eigene Kaskade. Merge und Reduce behalten ihre bisherigen Größen.

Die parallele Auswahl summiert die Häufigkeiten von 256 Leistungsklassen
mit 64 Threads. Jeder Thread liest vier aufeinanderfolgende Klassen.
Der Grenzwert bleibt bei 64 Emittern. Die Feinauswahl innerhalb der
letzten Klasse bleibt seriell. `tests/gi_emitter_select.py` vergleicht
die sechs Ergebniswörter für 297 Histogramme auf Vulkan. Alle stimmten
byteweise überein. `tests/gi_cascade_batches.py` prüft die vier Breiten
mit getrennten und gemeinsamen Dispatches.

### Vergleich mit c6e4383

In Room 2 waren die drei bisherigen Optionen in allen Läufen aktiv.
Die Messbedingungen entsprechen dem vorherigen Test. Mit
`KROM_RC_PROFILE=1` lag der Median für EmitterSelect der ersten Stufe
bei 22 µs mit einem Thread und bei 4 µs mit 64 Threads. Für TraceOpaque
lagen die Mediane bei 237 µs mit 8×8, 274 µs mit 8×4 und 292 µs mit
8×16. In diesen Detailmessungen variierten mehrere Gruppengrößen
gleichzeitig. Die Zeiten der überlappenden Schritte sind nicht addierbar.
Bei 32 Threads kosteten ClearBins und Accumulate im Median 59 und 213 µs,
bei 64 Threads waren es in der Referenz 26 und 139 µs.

Die folgende Tabelle zeigt die GPU-Zeit für Surface Cache und Radiance
Cascades ohne Detailprofilierung. Median und P95 sind jeweils der Median
der drei Laufwerte in Millisekunden. Mark, Count und Trace liefen mit 8×8.

| Threads Auswahl / Bins | Lauf 1 | Lauf 2 | Lauf 3 | Median | P95 |
|---|---:|---:|---:|---:|---:|
| 1 / 64 (Referenz) | 1,585 | 3,886 | 1,986 | 1,986 | 4,076 |
| 64 / 64 | 2,061 | 1,584 | 3,792 | 2,061 | 3,958 |
| 64 / 128 | 1,621 | 2,268 | 1,608 | 1,621 | 3,914 |

Blender nutzte gleichzeitig dieselbe GPU. Die Spannweite der Referenz
übersteigt den Unterschied zwischen den Varianten. Aus diesen Läufen
lässt sich kein verlässlicher Geschwindigkeitsgewinn für die gesamte GI
ableiten. Für eine Entscheidung die Messung bei freier GPU wiederholen.

Je 480 synchronisierte Vulkan-Bilder umfassen Ruhe, langsame Kamerafahrt,
Stopp und Bewegung des Würfels. Die mittlere absolute RGB-Abweichung
zur Referenz auf der Skala 0 bis 255 lag in diesen vier Abschnitten bei
0,21 / 0,21 / 0,18 / 0,19 für 64 / 64 und 0,14 / 0,14 / 0,14 / 0,15 für
64 / 128. Zwei Aufnahmen mit der alten Programmdatei unterschieden sich
um 0,24 / 0,28 / 0,20 / 0,15. Die Bilder sind nicht identisch. Bei
64 / 128 betrug die größte Einzelabweichung während der Fahrt 22 Stufen
gegenüber 11 beim Wiederholen der Referenz. Das Maximum lag in Bild 231
am rechten Bildrand (x = 959, y = 381). Die Ursache ist offen.

Im dunklen Bodenbereich änderten sich einzelne Kanäle bei ruhender Kamera
und nach dem Stopp um höchstens eine Stufe pro Bild. Im Schattenbereich
blieben die Sprünge von bis zu 78 bzw. 62 Stufen in allen drei Aufnahmen
bestehen. Eine Freigabe steht aus. Es fehlen insbesondere Bildfolgen unter
DirectX 11, für die übrigen Gruppengrößen und auf großen gleichmäßigen
Bodenflächen. DXC-Kompilierung für DXIL deckt den FXC-Pfad unter DX11
nicht ab. Alle neuen Optionen behalten deshalb die bisherigen Standardwerte.

## Nachmessung ohne Blender

In drei abwechselnden Durchläufen ohne Blender lag die bisherige Referenz
(1 / 64) bei 1,549 / 1,544 / 1,546 ms für die GI. Die Variante mit 64
Threads für die Lichtauswahl und 128 für die Bins erreichte 1,535 / 1,529 /
1,530 ms. Das ergibt rund 1,1 % weniger Zeit im Median. Der frühere große
Abstand unter konkurrierender Last ließ sich nicht wiederholen.

## Sechs weitere Versuche

Die folgenden Optionen sind standardmäßig aus. Jeweils vor dem Start auf
`1` setzen. Die folgenden Messungen verwenden die vorherige Konfiguration
mit 8×8, 8×8, 128 und 64 aus Commit `237b3ac` und die drei ursprünglichen
Optionen. Die Messwerte gelten für die GTX 1660 SUPER in Room 2 bei
960 × 540 unter Vulkan.

| Variable | Funktion und Grenzen |
|---|---|
| `KROM_RC_COMPACT` | Ein zusätzlicher Pass sammelt aktive Texel einschließlich der reinen Lichtproben. Trace liest die Liste per DispatchIndirect. Die Reihenfolge der atomaren Zuteilung kann sich ändern. |
| `KROM_RC_SPARSE` | Spezialisiert Trace für die platzsparenden Strahlendaten. Die kompakte Liste enthält diese Spezialisierung bereits. |
| `KROM_RC_LOW_STORAGE` | Ersetzt das lokale Array mit 64 Gewichten je Thread durch eine zweite Auswertung bis zum ausgewählten Licht. |
| `KROM_RC_SHARED_GUIDE` | Verwendet die bereits gemeinsam geladenen Richtungen und Lichtwerte für das Lernen der adaptiven Hemisphäre. |
| `KROM_RC_WAVES` | Verwendet bei `KROM_RC_SELECT_THREADS=64` und Vulkan mit arithmetischen Subgruppenoperationen zwei Wave-Maxima vor den atomaren Aktualisierungen. DX11 behält den bisherigen Pfad. |
| `KROM_RC_ASYNC_CLEAR` | Verschiebt nur das Leeren der Tabellen auf die zweite Queue derselben Vulkan-Grafikfamilie. Ohne zweite Queue oder bei vorheriger Puffernutzung bleibt der Dispatch inline. |

Die Strahlenliste wächst rückwärts vom Ende des freien Bereichs bis zu den
Strahlendaten. Je Texel passen zwölf Wörter für die Daten und ein Index in
den vorhandenen Speicher. Hinzu kommen ein Zähler und zwölf Bytes im
indirekten Argumentpuffer. Über der Kapazität oder ohne indirekte Dispatches
bleibt der normale Trace aktiv. Die LOD-Auswahl, der Strahlenumfang und
die zeitliche Gewichtung bleiben gleich. `tests/gi_ray_list.py` prüft für
32, 64 und 128 Threads auch leere Listen, Restgruppen, die beiden Grenzen
und die genau einmalige Verarbeitung der aktiven Texel.

Beim asynchronen Leeren signalisiert die Grafik-Queue nach den vorherigen
Arbeiten ein Semaphor. Die zweite Queue wartet darauf, führt Clear aus und
signalisiert den Abschluss. Die Grafik-Queue wartet in der Compute-Stufe.
Beide Command Buffer gehören zum selben Frame-Pool und werden über die
Grafik-Fence freigegeben. Der Clear-Zeitstempel der Grafik-Queue erfasst
dann nur noch das Aufzeichnen der Zeitmarken auf dieser Queue. Für diesen
Vergleich zählt die Bildzeit. Ob tatsächlich gleichzeitig gerechnet wird,
hängt vom Treiber ab.

### Einzelmessungen

Mit `KROM_RC_PROFILE=1` ergaben sich folgende Mediane aus jeweils 477
GPU-Zeitstempelsätzen. Die Messungen testen jeweils den angegebenen
Schritt. Für den gemeinsamen Speicher war die adaptive Hemisphäre in
beiden Läufen aktiv.

| Schritt | Referenz | Versuch |
|---|---:|---:|
| TraceOpaque mit Listenaufbau | 229,57 µs | 19,49 + 178,46 µs |
| TraceOpaque nur mit Spezialisierung | 229,57 µs | 228,00 µs |
| TraceOpaque mit neu berechneten Gewichten | 229,57 µs | 232,38 µs |
| Irradiance mit adaptiver Hemisphäre | 76,86 µs | 77,06 µs |
| EmitterSelect, erste Stufe mit Wave-Operationen | 3,94 µs | 3,90 µs |

Der native Vulkan-Vergleich der Wave-Auswahl mit der seriellen Variante
ergab identische Ergebnisse für alle 297 Histogramme. DXC benötigt dafür
mindestens das Vulkan-1.1-Ziel. Nur Shader mit expliziter Markierung
verwenden dieses Ziel. Der erste Kombinationslauf mit einem Shaderfehler
wurde verworfen und nach der Korrektur neu ausgeführt.

### Zeit ohne Detailprofilierung

| Variante | Läufe | GI Median | GI P95 | Bildzeit Median | Bildzeit P95 |
|---|---:|---:|---:|---:|---:|
| Referenz | 3 | 1,539 ms | 1,820 ms | 5,081 ms | 9,548 ms |
| Kompakte Liste | 3 | 1,507 ms | 1,774 ms | 5,049 ms | 9,956 ms |
| Zweite Queue | 1 | 1,660 ms | 1,871 ms | 5,346 ms | 10,349 ms |
| Liste und zweite Queue | 1 | 1,624 ms | 1,907 ms | 5,316 ms | 10,409 ms |
| Alle sechs Optionen | 1 | 1,614 ms | 1,801 ms | 5,295 ms | 10,501 ms |

Die GI-Spalten summieren die mit Grafik-Zeitstempeln gemessenen
GI-Pässe pro Bild. Die Arbeit der zweiten Queue ist darin nur indirekt
über Wartezeiten enthalten. Die Bildzeiten stammen aus den Abständen von
480 aufeinanderfolgenden Zeitwerten aus `timing.csv`. Bei drei Durchläufen
steht in jeder Spalte der Median der drei jeweiligen Kennwerte.

Ein Referenzlauf fiel mit 2,231 ms GI-Zeit auf, die übrigen beiden
lagen bei 1,539 und 1,529 ms. Die drei Listenläufe ergaben 1,518 / 1,507 /
1,507 ms. Die rund 2 % Verbesserung des GI-Medians bedeuten keine
gleichmäßigeren FPS. Das P95 der gesamten Bildzeit war mit Liste höher.
Die zweite Queue erhöhte in dieser Szene den Aufwand. Für einen
generellen Einsatz gibt es auf dieser GPU keine Empfehlung.

### Register und Bildstabilität

`KROM_VK_PIPELINE_STATS=1` erfasst nun auch Compute-Pipelines.
Der Treiber meldet für TraceOpaque mit und ohne Gewichtsarray 80 Register.
Damit ist keine Reduktion des Registerdrucks belegt. Bei 16 384
synthetischen Stichproben wählte die Neuberechnung immer dasselbe Licht.
Bei 3 525 Wahrscheinlichkeiten unterschieden sich die letzten Bits,
die größte absolute Differenz lag bei 1,79 × 10⁻⁷.

Je 480 Vulkan-Bilder nach 360 Aufwärmbildern wurden zeitlich abgeglichen.
Die zweite Szene ist eine Kopie von Room 2 mit gleichmäßigen weißen
Materialien an Boden und Wand sowie aktivierter adaptiver Hemisphäre.
Die Tabelle zeigt die mittlere absolute RGB-Abweichung in Stufen von 0 bis
255 gegenüber der jeweiligen Referenz. Jede Spalte umfasst 120 Bilder.

| Szene und Variante | Ruhe | Fahrt | Stopp | Bewegter Würfel |
|---|---:|---:|---:|---:|
| Room 2, Liste | 0,342 | 0,239 | 0,261 | 0,310 |
| Room 2, alle | 0,224 | 0,183 | 0,214 | 0,307 |
| Gleichmäßige Flächen, Liste | 0,731 | 0,673 | 0,584 | 0,289 |
| Gleichmäßige Flächen, alle | 0,334 | 0,253 | 0,204 | 0,215 |

Im Bodenausschnitt schwankten einzelne Kanäle in Ruhe und nach dem Stopp
bei allen sechs Sequenzen um höchstens eine Stufe zwischen zwei Bildern.
Die weiche Schattenkante in Room 2 zeigte weiterhin einzelne Sprünge von
78 Stufen in Ruhe und 62 nach dem Stopp, mit Liste einmal bis 79 in Ruhe.
In der hellen Testkopie lagen diese Maxima bei 56 und 41 Stufen.

Eine Wiederholung der hellen Referenz ergab 0,211 / 0,196 / 0,265 / 0,290
Stufen Abweichung. Im Messfeld des hellen Bodens lag die mittlere Helligkeit
in Ruhe bei 73,23 und 73,53 in den Referenzen, bei 75,47 mit Liste und
73,96 mit allen Optionen. Die Abweichung der Liste übersteigt damit die
beobachtete Streuung der Referenzen. Eine mögliche Ursache ist die geänderte
Vergabereihenfolge der Stichproben. Die Ursache ist noch nicht gesichert.
Alle Varianten bleiben aus. Für DX11 fehlen FXC- und Bildtests, für höhere
Auflösungen und die übrigen Einzelvarianten fehlen Bildfolgen.

### Vulkan-Validierung

Der Vergleich mit der Khronos-Schicht 1.3.204 meldete bei aktiviertem
`KROM_OPT_RC_OVERLAP` mit und ohne die sechs neuen Optionen je 2 571
Lese- nach Schreibzugriffen und 857 Schreib- nach Lesezugriffen an
Bindung 49. Die gepaarten Dispatches verwenden getrennte Wortbereiche
desselben Puffers. Die Validierung sieht den gesamten gebundenen Bereich.
Mit deaktiviertem Overlap und allen sechs neuen Optionen einschließlich
der zweiten Queue traten keine Synchronisationsmeldungen auf. Overlap
bleibt ein separater, standardmäßig deaktivierter Versuch.

Die Validierung meldet auch in der Referenz eine Abweichung zwischen
RGBA- und BGRA-Format beim Zeichnen. Die lokale ältere Schicht erkennt
die EXT-Mesh-Strukturen nicht. Die Kontrollläufe verwendeten daher
`KROM_DISABLE_MESH_SHADER=1`. Die Formatmeldung blieb bestehen. Eine
vollständig fehlerfreie Vulkan-Validierung steht aus.
