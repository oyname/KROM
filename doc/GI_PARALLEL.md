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
Dispatch ordnet jeder Gruppe genau eine Kaskade zu. Bei voller Belegung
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
