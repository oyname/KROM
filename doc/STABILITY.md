# Versuche zur Bildstabilität

Alle Varianten bleiben im normalen Build aus. Vor dem Editorstart die gewünschte Umgebungsvariable setzen und für den Referenzlauf entfernen. Die Schalter gehören zu den Add-ons Forward, Surface Cache und SSR. Der Engine-Kern bleibt unverändert.

| Variable | Wirkung |
|---|---|
| KROM_TAA_DEPTH=1 | Speichert die vorherige Tiefe pro Ansicht. Prüft die erwartete Tiefe am zurückprojizierten Punkt und bei Abweichung in der 3×3-Umgebung. Verringert den Anteil des vorigen Bilds bei Bewegung. Der separate Durchlauf für bewegte Objekte benötigt vier Kanäle. |
| KROM_MIRROR_MOTION=1 | Aktiviert die bestehende Spiegelreprojektion für ebene, glatte Flächen im Compute-Pfad für Reflexionen. Reduziert den Anteil des Vorbildes bei Bewegung des Spiegelbilds bis auf null bei sechs Pixeln. Zwei Puffer mit jeweils 32 Byte pro Pixel plus Transformationsdaten. Überschreibt die CMake-Voreinstellung auch mit 0. |
| KROM_PROBE_SOBOL=1 | Ersetzt die R2-Versätze der Screen Probes durch digital verschobene Sobol-Punkte je 8×8-Gruppe. Anzahl der Strahlen bleibt gleich. |
| KROM_MOVING_SHADOWS=1 | Der erste akzeptierte Schattenblocker im Surface Cache liefert das Ruhebit. Bei fehlendem Ruhebit erhalten neue direkte Lichtwerte mindestens 35 % Gewicht. Auch neue und kürzlich angehaltene Objekte zählen dazu. Ein verschwundener Blocker wird damit nicht direkt erkannt. |
| KROM_SEPARATE_FILTERS=1 | Gewichtet die vorhandenen getrennten Filter für diffuse Bestrahlung nach Helligkeitskontrast und für Reflexionen nach Rauheit und Normalen. |
| KROM_TAA_DEBUG=1, 2 oder 3 | Setzt aktives TAA voraus und aktiviert den Tiefentest. 1 zeigt Bewegung in Rot und Grün und Objektvektoren in Blau. 2 zeigt Tiefenfehler in Rot und Tiefenänderung in Grün. 3 zeigt die Verwerfung der Historie in Magenta. |

## Vulkan-Vergleich vom 28. Dezember 2026

GTX 1660 SUPER, Linux, 1244 × 672, Screen Probes, 2× MSAA, TAA und SSR. In einer Testkopie von Level 3 aktiviert das Skript direkt Modus 2 mit 500 Autos und 500 Drachen. Fünf Aufnahmen in Ruhe, 16 Rotationsschritte zu je 10 ms Simulationszeit und sechs Aufnahmen nach dem Stopp. Danach kontinuierliche Bewegung. GPU-Median aus fünf Fenstern zu je 60 Bildern, jeweils ein Durchlauf. Die Messbereiche überschneiden sich.

| Level 3 | GPU gesamt in ms | TAA in ms |
|---|---:|---:|
| Referenz | 11,93 | 0,22 |
| Tiefentest allein | 12,47 | 0,76 |
| Alle Versuche ohne Diagnosebild | 12,48 | 0,78 |
| Alle außer Tiefentest und Diagnosebild | 11,62 | 0,22 |

In Room 2 und der Autoszene folgen auf sechs Ruheaufnahmen fünf Stichproben während einer Kamerafahrt und acht nach dem Anhalten. Die Tabelle zeigt mittlere absolute Änderungen der RGB-Mittelwerte je Pixel zwischen aufeinanderfolgenden Aufnahmen auf einer Skala von 0 bis 255. Ausschnitte in Room 2 jeweils 150 × 104 Pixel ab (553, 278) und (754, 435). Aufnahmeintervalle variieren.

| Room 2 | Wand Ruhe | Wand Stopp | Boden Ruhe | Boden Stopp |
|---|---:|---:|---:|---:|
| Referenz | 0,024 | 0,147 | 0,105 | 0,166 |
| Alle Versuche | 0,102 | 0,790 | 0,087 | 0,214 |
| Ohne Sobol | 0,031 | 0,211 | 0,082 | 0,182 |

Mit allen Versuchen sank der FPS-Median im Editor in Room 2 von 101,51 auf 93,56 und beim Auto von 102,93 auf 93,91. Am Auto änderte sich der mittlere absolute Unterschied je Farbkanal nach dem Stopp von 0,0184 auf 0,0201. Die Autoszene allein belegt keine korrekte Spiegelreprojektion.

Keine Freigabe. Die Wand ist mit Sobol unruhiger. Die erste Fassung des Tiefentests verstärkte Helligkeitssprünge an dünnen Konturen und wurde ersetzt. Die gemeldeten DDGI-Kacheln, Lichtflecken und hellen Bewegungskanten sind weiterhin offen. Für die Abnahme fehlen identische Bildfolgen unter DirectX 11, ein gezielter Test mit bewegtem Spiegelbild und ein Vergleich auf einem großen einfarbigen Boden. Room 2 hat einen strukturierten Boden.
