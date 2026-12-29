# Batching und Threadgruppengrößen der Radiance Cascades

`KROM_OPT_RC_BATCH=1` fasst für ClearBins und Accumulate jeweils die
vier Kaskaden in einem Dispatch zusammen. Die Option ist standardmäßig
aus und wird vor dem Prozessstart gesetzt.

## Abhängigkeiten

Jede aktive Sonde belegt je nach Kaskade 128, 512, 2 048 oder 8 192
Richtungen. Insgesamt passen 3 670 016 Bins in die vier Pools. Bei 64
Threads sind das höchstens 57 344 Gruppen. Der indirekte Dispatch nutzt
nur die aktiven Bereiche. Der direkte Ersatzpfad deckt den ganzen Pool ab.

`RcResolveBatchBin` liest die vier Sondenzähler an festen Adressen und
begrenzt sie vor der Multiplikation auf die Poolgrößen. Für die Anzahlen
`n0` bis `n3` trennt die Grenze `n0 + n1` das erste Kaskadenpaar vom zweiten.
Ein zweiter Vergleich mit `n0` oder `n0 + n1 + n2` ergibt die Kaskade.
Bei Gleichheit geht der Index in den folgenden Bereich. So bleiben auch
mehrere leere Kaskaden korrekt. Der lokale Index ist die Differenz zum
Bereichsanfang. Ein Vergleich mit der Gesamtsumme verwirft überzählige
Threads ohne erneutes Lesen des ausgewählten Zählers. Die Zuordnung gilt
pro Thread, auch wenn eine Gruppe mit 256 Threads zwei Kaskaden berührt.

Die Aufteilung folgt dem Prinzip, ungleich große Arbeitsbereiche über
Präfixsummen zu adressieren, wie in [Osama et al., A Programming Model
for GPU Load Balancing](https://arxiv.org/abs/2301.04792). Hier genügen
vier Bereiche und zwei Vergleiche zur Bereichswahl. Die Implementierung
benötigt weder einen zusätzlichen Dispatch noch einen Indexpuffer.
Die Trennung von Strahlbeiträgen und anschließendem Zusammenführen folgt
[Freeman et al., Split Radiance Cascades](https://arxiv.org/abs/2607.20384).
Die Speicheradressen, Strahlenzahl, zeitliche Gewichtung und Auflösung
bleiben erhalten. Trace bleibt zwischen ClearBins und Accumulate. Reduce
und Merge laufen von außen nach innen in ihrer bisherigen Reihenfolge.

Die Sondenschritte und die nachfolgende Lichtauswahl verwenden gWork
(u1, Vulkan-Bindung 49). Nach jedem direkten und indirekten Dispatch
setzt Vulkan eine Speicherbarriere. So kann EmitterSelect die Histogramme
von EmitterPower lesen. Emitters schreibt anschließend die Liste, bevor
EmitterSort, Chain und Trace darauf zugreifen.

Für implizite Layoutwechsel beim Texturlesen gelten dieselben Zielstufen
und Zugriffsrechte wie für explizite Zustandswechsel. Damit ist der erste
Compute-Zugriff auf die Tiefe (Bindung 24) abgedeckt.
Die bestehende Vulkan-Meldung zum abweichenden RGBA- und BGRA-Format
beim Zeichnen bleibt offen.

## Prüfung

Die WARP-Tests in `krom_tests --gi` prüfen die serielle und parallele
Lichtauswahl bei mehr als 64 Lichtquellen mit demselben Arbeitspuffer.
Die serielle Verfeinerung bei Gleichstand läuft in einem eigenen Zweig.
Beim vorherigen frühen Rücksprung nach dem parallelen Scan übersprang
WARP diesen Schritt. `tests/gi_emitter_select.py` vergleicht die serielle
und parallele Klassenauswahl auf Vulkan.

Mit `tests/capture_gallery.py` und `--room` dieselbe Room-2-Kopie mit
`--fixed-60hz` einmal ohne und einmal mit Batching aufzeichnen.
Die Bildfolgen mit `tests/compare_rendering.py` vergleichen. Für die
Wand- und Bodenmessung in `tests/gallery_stability.py` muss die angegebene
Kamera mit der Spielkamera übereinstimmen. Die Vergleichsläufe nutzen die
ursprüngliche Room-2-Kameraposition zur Projektion der Messfelder.

Für Zeitmessungen zusätzlich `KROM_PERF_GPU_PASSES=1` und `--timing-only`
verwenden. `tests/gallery_gpu_passes.py` summiert die GI-Pässe je Bild
ohne doppelte Zählung der Detailmessungen. `tests/gi_cascade_batches.py`
prüft mit DXC, spirv-val und wgpu die indirekten Argumente sowie die
Zuordnung bei leeren, teilweise belegten, vollen und überbelegten Kaskaden.

## Historische Messung auf der GTX 1660 SUPER

Der Vergleich mit `09d8d90` aus PR #185 nutzte eine frühere Kombination
von Optimierungen. Er misst die Wirkung von Batching nicht isoliert.

Linux, Vulkan, Room 2 mit rechteckigem Flächenlicht, Strahl-Schatten,
960 × 540 Pixel, Schattenkarten mit 512 Pixeln Kantenlänge, GI Hoch,
Radiance Cascades, schneller Modus aus. Je drei Zeitläufe mit 480 Bildern
und 477 GPU-Zeitstempelsätzen nach 360 Aufwärmbildern. Die Werte sind
die Mediane der drei jeweiligen Laufstatistiken in Millisekunden.

| Messwert | #185 | Frühere Kombination |
|---|---:|---:|
| GI gesamt, Median | 1,618 | 1,557 |
| GI gesamt, P95 | 2,027 | 1,925 |
| Radiance Cascades vor Filterung, Median | 0,976 | 0,912 |
| Davon Accumulate, Median | 0,157 | 0,136 |

Die Laufzeiten der übrigen Pässe schwanken.

Die 480 synchronisierten Bilder je Variante umfassen Ruhe, Kamerafahrt,
Stopp und einen bewegten Würfel. In diesen vier Abschnitten betrug die
mittlere absolute RGB-Abweichung zu #185 rund 0,17 / 0,18 / 0,15 / 0,16
auf einer Skala von 0 bis 255. Auch zwei Referenzläufe unterschieden sich
um 0,20 / 0,23 / 0,29 / 0,24. Der dunkle Boden schwankt leicht.
Im untersuchten Bodenausschnitt betrug der größte Sprung zwischen
aufeinanderfolgenden Bildern in Ruhe und nach dem Stopp jeweils eine Stufe.
Im Bereich der weichen Schattenkante waren bereits in #185 einzelne
Sprünge bis 78 Stufen messbar, ebenso im Versuch. Diese Schwankungen
bleiben offen. Die Bildprüfung
unter DirectX 11, bei höheren Auflösungen und in größeren Szenen steht aus.

## Threadgruppengrößen

Die Optionen gelten ab Prozessstart. Ohne Angabe oder bei unbekannten
Werten gilt der Standard des jeweiligen Backends. Die Shader und die direkten sowie
indirekten Dispatches verwenden dieselbe Einstellung.

| Variable | Standard | Weitere Werte | Rechenschritt |
|---|---|---|---|
| `KROM_RC_PROBE_THREADS` | `8x8` | `8x4`, `16x8` | Mark, Count |
| `KROM_RC_TRACE_THREADS` | `8x8` | `8x4`, `8x16` | Trace inklusive Opaque und MSAA |
| `KROM_RC_BIN_THREADS` | `64` | `32`, `128`, `256` | ClearBins, Accumulate |
| `KROM_RC_SELECT_THREADS` | Vulkan `64`, sonst `1` | `1` oder `64` | Auswahl der Emitterklassen |

Bei 32 Threads verteilt der Dispatch die Arbeit auf zwei Zeilen, damit
die X-Dimension auch bei vollem Pool unter 65 536 Gruppen bleibt. Bei 256
Threads kann eine Gruppe zwei Kaskaden abdecken. Jeder Thread bestimmt
seine eigene Kaskade. Merge und Reduce behalten ihre bisherigen Größen.

Für den seriellen Vergleich unter Vulkan vor dem Start
`KROM_RC_SELECT_THREADS=1` setzen. Unter DirectX 11 bleibt die serielle
Auswahl der Standard. Der DX11-Bildvergleich steht aus.

Die parallele Auswahl summiert die Häufigkeiten von 256 Leistungsklassen
mit 64 Threads. Jeder Thread liest vier aufeinanderfolgende Klassen.
Der Grenzwert bleibt bei 64 Emittern. Die Feinauswahl innerhalb der
letzten Klasse bleibt seriell. `tests/gi_emitter_select.py` vergleicht
die sechs Ergebniswörter für 297 Histogramme auf Vulkan. Alle stimmten
byteweise überein. `tests/gi_cascade_batches.py` prüft die vier Breiten
mit getrennten und gemeinsamen Dispatches.

### Vulkan-Standard für die Lichtauswahl

Die SPIR-V-Dateien des Editors enthielten ohne Schalter 64×1×1 Threads
und mit `KROM_RC_SELECT_THREADS=1` einen Thread. In Room 2 mit hellem
Boden und aktiver GI betrug die mittlere absolute RGB-Abweichung zwischen
beiden Varianten 0,49 / 0,58 / 0,52 / 0,58 von 255 für Ruhe, Fahrt, Stopp
und bewegtes Objekt (je 120 Bilder). Die Auswahltests sind bytegleich,
die gerenderten Bilder unterscheiden sich. Am Boden änderten sich
einzelne Farbkanäle in Ruhe und nach dem Stopp um höchstens eine Stufe
pro Bild. An der Schattenkante blieben die bekannten Sprünge bestehen
(seriell 56 / 41, parallel 56 / 42).

### Vergleich mit c6e4383

In Room 2 war die damalige Kombination in allen Läufen aktiv.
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
nicht ab. Die abweichenden Gruppengrößen für Mark, Count, Trace und Bins bleiben
optional.

## Nachmessung ohne Blender

In drei abwechselnden Durchläufen ohne Blender lag die bisherige Referenz
(1 / 64) bei 1,549 / 1,544 / 1,546 ms für die GI. Die Variante mit 64
Threads für die Lichtauswahl und 128 für die Bins erreichte 1,535 / 1,529 /
1,530 ms. Das ergibt rund 1,1 % weniger Zeit im Median. Der frühere große
Abstand unter konkurrierender Last ließ sich nicht wiederholen.
