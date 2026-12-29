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
Die Vulkan-Validierung meldet bei Overlap Lese- und Schreibkonflikte an
Bindung 49. Die gepaarten Dispatches verwenden getrennte Wortbereiche im
selben Puffer. Overlap bleibt standardmäßig deaktiviert.
Die bestehende Vulkan-Meldung zum abweichenden RGBA- und BGRA-Format
beim Zeichnen bleibt offen.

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

## Kompakte Strahlenliste

Mit `KROM_RC_COMPACT=1` sammelt BuildList aktive Texel einschließlich
der reinen Lichtproben. RankList und Trace verwenden dieselben indirekten
Dispatch-Argumente. Die Liste wächst rückwärts vom Ende des freien
Bereichs bis zu den Strahlendaten. Pro Texel belegen Daten und Index
zusammen 13 Wörter. Hinzu kommen ein Zähler und zwölf Bytes im indirekten
Argumentpuffer. Über der Kapazität oder ohne indirekte Dispatches
bleibt der normale Trace aktiv.

BuildList verteilt die Kandidaten jeder Sonde anhand des Pixelindex
auf 112 Listen. RankList zählt über zwei Histogramme getrennt die
vorhergehenden Hemisphärenstrahlen und Lichtproben. Innerhalb einer
Liste entscheidet der kleinere Pixelindex. Die ersten 128 Lichtproben
je Sonde erhalten einen Platz. Als Zwischenspeicher dienen die bis
Trace freien Strahlendaten und Lichtproben. Viele Texel einer einzigen
Sonde können die Suche innerhalb ihrer Listen verteuern.

Bei gleicher Kandidatenmenge und räumlicher Sondenverteilung bleiben
die Nummern auch bei anderer Ausführungsreihenfolge gleich. Die
Rotation je Frame und die adaptive Auswahl bleiben aktiv.
`tests/gi_ray_list.py` prüft leere Listen, Restgruppen, Speichergrenzen
und die genau einmalige Verarbeitung aktiver Texel. Der Rangtest
vergleicht 2.049 Texel bei drei Permutationen der Eingaben und
Sondenplätze mit einer CPU-Sortierung für 32, 64 und 128 Threads.
Er umfasst zwei LODs und mehr als 128 Lichtproben je Sonde.

### Vulkan-Vergleich mit der bisherigen kompakten Liste

Room 2, 960 × 540, feste Zeitschritte von 1/60 s, GTX 1660 SUPER.
Mit hellem Boden und adaptiver Hemisphäre stieg die GPU-Zeit für
Surface Cache und Radiance Cascades im Median von 1,541 auf 1,619 ms,
im 95. Perzentil von 1,910 auf 2,043 ms. RankList allein brauchte
im separaten Profillauf 0,042 ms im Median.

Zwei separate Kontrollläufe ergaben in den Frames 120, 181, 242
und 303 jeweils identische Sondenzahlen und Hemisphärenstrahlzahlen
ohne gemeldeten Überlauf. Der Zähler für gerichtete Strahlen stand
jeweils auf null. Für die Zuteilung an Lichtquellen gilt daher nur
der separate GPU-Rangtest als Nachweis.

Die 480 Bilder je Sequenz umfassen Stillstand, Kamerafahrt, erneuten
Stillstand und einen bewegten Würfel. Im dunklen Bodenausschnitt sank
die mittlere absolute RGB-Änderung zwischen Bildern bei ruhender Kamera
von 0,0182 auf 0,0096 auf der Skala 0 bis 255. Am hellen Boden blieb
sie fast gleich (0,0124 auf 0,0123). Zwischen zwei Wiederholungen
unterschied sich die mittlere Helligkeit des hellen Bodens zu Beginn
um 2,15 Stufen gegenüber 0,13 zuvor. An der weichen Schattenkante
blieben die Sprünge einzelner Farbkanäle bis 56 Stufen in der hellen
und 78 in der dunklen Szene bestehen. Die Ursache der Unterschiede
zwischen Läufen ist offen. Der DX11-Bildvergleich steht aus.
Die kompakte Liste bleibt standardmäßig deaktiviert.
