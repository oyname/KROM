# Vulkan-GI · Strahlen der Radiance Cascades

Der Vergleich beginnt bei `fdc7d42`, nach der [ersten Optimierung der Lichtkaskaden](VULKAN_GI_LEVEL3.md). Die neue Fassung ändert ausschließlich `RC_TRACE` in [radiance_cascades.hlsl](../shaders/radiance_cascades.hlsl).

## Messung

Jeder Stand lief über MCP in einem einzelnen unsichtbaren Vulkan-Editor. Die Testkopie des DemoProject lief auf einer GTX 1660 mit 1244 × 720 Pixeln, unbegrenzter Bildrate und RelWithDebInfo. GI auf Hoch, TAA, 2× MSAA, LOD und Verdeckungsprüfung blieben aktiv. Die Position der Kamera und die Einstellungen wurden pro Lauf geprüft.

- Room 2 innen mit Blick auf den Würfel, das Punktlicht und die Steinwand. Für den Bildvergleich stand der Würfel auf x = 5,64. Im Bewegungstest lief das ursprüngliche Skript.
- Level 3 am Start und in der Ferne mit 500 Drachen, 500 Autos und 240 UV-Varianten im Stillstand.
- Zwei Läufe pro Stand und Ansicht mit je drei Messblöcken zu 120 Frames. Vor jedem Block liefen mindestens 45 Aufwärmframes. Die Zeitmessungen stammen aus `frame_stats` mit `series` und `gpuPasses`. Die Vulkan-Validierung lief separat.
- Die Strahlenzeit ist der Median von `RadianceCascades.Rays` einschließlich Auswahl der selbstleuchtenden Objekte. Die GI-Zeit ist der Median der pro Frame addierten Zeiten von Surface Cache, Radiance Cascades, beiden Blur-Pässen und Upsampling. FPS ergeben sich aus 1000 geteilt durch die mittlere Framezeit.

## Messergebnisse

Jeweils ursprünglicher → optimierter Stand. Zeitangaben in Millisekunden.

| Ansicht | Strahlen | Strahlen P95 | GI gesamt | GPU gesamt | FPS |
|---|---:|---:|---:|---:|---:|
| Room 2 bewegt | 1,92 → 1,61 | 2,18 → 1,90 | 4,07 → 3,73 | 11,96 → 11,61 | 77,48 → 79,27 |
| Room 2 still | 1,88 → 1,65 | 2,17 → 2,04 | 4,06 → 3,79 | 11,56 → 11,32 | 76,79 → 79,59 |
| Level 3 Start | 3,17 → 2,46 | 3,40 → 3,05 | 8,63 → 8,06 | 16,32 → 15,47 | 58,29 → 60,85 |
| Level 3 Ferne | 0,33 → 0,34 | 0,51 → 0,50 | 2,40 → 2,40 | 7,35 → 7,16 | 97,53 → 98,37 |

Die Strahlenzeit fiel in beiden Durchläufen im Innenraum und am Start von Level 3. Im zweiten Durchlauf am Start sank sie von 2,96 auf 2,70 ms, während der Hauptpass für opake Geometrie von 3,00 auf 3,35 ms stieg und die Bildrate von 61,23 auf 57,62 FPS fiel. Andere Pässe und einzelne langsame Frames beeinflussen das Gesamtergebnis. Die FPS-Gewinne der zusammengefassten Messung sind daher keine garantierte Steigerung. In der Ferne blieb die gesamte GI-Zeit gleich.

## Änderungen und verworfene Versuche

Der Shader verwendet die Zelle des Strahlursprungs und den zugehörigen Tabellenwert erneut. Er summiert dieselben drei möglichen Versätze der Strahlenfolge und liest den letzten, ungenutzten Elternindex nicht mehr. Die kurze Schleife hat eine feste Obergrenze. Fehlt eine übergeordnete Probe, endet die Suche wie zuvor.

Tiefe und Licht teilen sich pro Kaskade die Suche nach Probe und Richtung. Die ersten drei Kaskaden erhalten weiterhin die Tiefe, auch nach einem frühen Treffer. Das Licht wird bis einschließlich der Kaskade des Treffers gezählt. Weder die Strahlenzahl noch die Berechnung der Richtungen, die Suche nach dem nächsten Treffer, die neun Abfragen des Surface Cache oder die zeitliche Filterung wurden reduziert.

Die einzelnen Versuche wurden in allen vier Ansichten gemessen. Die folgende Tabelle zeigt die Strahlenzeit je Versuch für den ersten Lauf mit 360 Frames pro Ansicht.

| Versuch | Room 2 bewegt | Room 2 still | Level 3 Start | Level 3 Ferne |
|---|---:|---:|---:|---:|
| Ausgangspunkt | 1,91 | 1,96 | 3,23 | 0,33 |
| Gemeinsame Suche für Tiefe und Licht | 1,73 | 1,96 | 3,05 | 0,33 |
| Zusätzlich Sonderpfad für Materialien ohne Eigenleuchten, verworfen | 1,75 | 1,90 | 3,15 | 0,33 |
| Statt des Sonderpfads die neun Lichtabfragen ausgerollt, verworfen | 1,97 | 2,08 | 3,01 | 0,34 |
| Gemeinsame Suche plus optimierter Strahlenindex | 1,51 | 1,63 | 2,27 | 0,33 |

Die zusätzliche Materialprüfung zahlte sich in diesen Szenen nicht verlässlich aus. Das Ausrollen der neun Lichtabfragen kostete in Room 2 Zeit. Beide Änderungen wurden vollständig zurückgenommen.

## Kontrolle der Bildqualität

Ein separater Test mit Direct3D WARP führte die geänderten HLSL-Schleifen und ihre Vorgänger mit identischen synthetischen Eingaben aus. Für 4.096 Eingaben mit vollständigen und unterbrochenen Elternketten waren sämtliche Strahlenindizes identisch. Für die Verteilung von Tiefe und Licht wurden die vier Kaskaden auf getrennte Speicherbereiche abgebildet. Je Kaskade gab es drei Zustände (leer, vorhanden, nicht zugeteilt) und zwölf Trefferdistanzen einschließlich der Werte direkt vor, auf und hinter den drei Grenzen. Alle 972 Kombinationen erzeugten bitgleiche Ergebnisse. Der Test deckt die geänderten Schleifen ab. Die vollständigen Bilder stammen aus den Vulkan-Läufen.

Pro statischer Kamera wurden sechs Bildpaare verglichen. Die mittlere absolute Abweichung je RGB-Kanal auf einer Skala von 0 bis 255 lag in Room 2 bei 0,971, am Start von Level 3 bei 0,119 und in der Ferne bei 0,032. Auch innerhalb des ursprünglichen Stands variierten die Bilder mit aktiver GI, automatischer Belichtung und TAA. Der Sichtvergleich zeigte keine erkennbare Verschlechterung. Die Bilder sind nicht pixelgleich. Der bewegte Würfel war zwischen den Läufen zeitlich nicht synchronisiert und wurde nur zur Leistungsmessung verwendet.

Die separate Vulkan-Validierung meldete keine Fehler oder Warnungen. Die MCP-Diagnose `rc_probe_debug` meldete in allen vier Stichproben null Überläufe der Licht- und Tiefensummen.

Alle 756 Tests von `krom_tests` sowie die Tests für Build-Werkzeuge, Engine-Pfade und SDK-ABI bestanden. Der Shader-Test umfasste DX11 und Vulkan. Die Meldung von `ShaderRuntime` zum Herunterfahren außerhalb des Renderthreads trat bereits beim Ausgangsstand auf.
