# Batching und Threadgruppengrößen der Radiance Cascades

## Einstellungen

Die Umgebungsvariablen gelten für den gesamten Prozess. Ohne Angabe
oder bei unbekannten Werten gilt der jeweilige Standard. Die CPU und
der Shader-Compiler verwenden dieselben Einstellungen.

| Variable | Standard | Weitere Werte | Rechenschritt |
|---|---|---|---|
| `KROM_RC_PROBE_THREADS` | `8x8` | `8x4`, `16x8` | Mark, Count |
| `KROM_RC_TRACE_THREADS` | `8x8` | `8x4`, `8x16` | Trace inklusive Opaque und MSAA |
| `KROM_RC_BIN_THREADS` | `64` | `32`, `128`, `256` | ClearBins, Accumulate |
| `KROM_RC_SELECT_THREADS` | Vulkan `64`, sonst `1` | `1` oder `64` | Auswahl der Emitterklassen |
| `KROM_OPT_RC_BATCH` | `0` | `1` | Pro Pass alle vier Kaskaden gemeinsam verarbeiten |
| `KROM_RC_PROFILE` | `0` | `1` | GPU-Zeitstempel pro Kernel statt pro Gruppe von Arbeitsschritten |

Mit Batching führen ClearBins und Accumulate jeweils einen Dispatch aus,
sonst jeweils vier. Bei 32 Threads verteilt der Dispatch die Arbeit auf
zwei Zeilen, damit die X-Dimension auch bei vollem Pool unter 65 536
Gruppen bleibt. Merge und Reduce behalten ihre festen Gruppengrößen.

Die parallele Lichtauswahl verarbeitet 256 Leistungsklassen mit 64 Threads.
Sie wählt wie der serielle Pfad höchstens 64 Emitter aus. Die Feinauswahl
innerhalb der letzten Klasse bleibt seriell.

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

## Prüfung

Die WARP-Tests in `krom_tests --gi` prüfen die serielle und parallele
Lichtauswahl bei mehr als 64 Lichtquellen mit demselben Arbeitspuffer.
Die serielle Verfeinerung bei Gleichstand läuft in einem eigenen Zweig.
Beim vorherigen frühen Rücksprung nach dem parallelen Scan übersprang
WARP diesen Schritt. `tests/gi_emitter_select.py` vergleicht die serielle
und parallele Klassenauswahl auf Vulkan.

Der Vulkan-Test `tests/gi_cascade_batches.py` prüft die vier Bin-Breiten,
die indirekten Dispatch-Argumente, leere und überbelegte Kaskaden sowie
Bereichsgrenzen. Beide Python-Tests benötigen DXC, spirv-val und wgpu.

Für reine Zeitmessungen der Galerie `KROM_PERF_GPU_PASSES=1` und
`--timing-only` verwenden. `tests/gallery_gpu_passes.py` summiert die
GI-Pässe je Bild ohne doppelte Zählung der Detailmessungen. Die
[Windows-Testanleitung](GI_WINDOWS_TEST.md) beschreibt den isolierten
Batching-Vergleich, die Synchronisationsvalidierung und die Bildprüfung.

## Stand der Bildprüfung

Die bisherigen Windows-Messungen auf der GTX 1660 zeigten in Room 2
bei ruhender Kamera und nach dem Stopp an Wand und Boden Änderungen
unter einer RGB-Stufe je Frame. An der weichen Schattenkante blieben
nach dem Stopp Sprünge von bis zu etwa 29 Stufen unter Vulkan und
50 unter DX11. Die Messfelder ersetzen keine vollständige Sichtprüfung.
Die Bildstabilität bei anderen Auflösungen und in größeren Szenen
bleibt zu prüfen.
