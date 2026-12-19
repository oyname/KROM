# Vulkan-GI in Level 3

Die GPU-Zeit für die indirekte Beleuchtung sank am Start von 9,28 auf 8,95 ms und in der Ferne von 2,58 auf 2,38 ms. Den größten messbaren Unterschied machte das Zusammenführen der Lichtkaskaden. Die Bildrate stieg in diesem Stresstest leicht. Aus den Messungen lässt sich keine feste FPS-Steigerung für andere Szenen ableiten.

## Messaufbau

Ausgangspunkt war `3677128`. Je Stand lief ein frisch gestarteter, unsichtbarer Vulkan-Editor über MCP mit einer isolierten Kopie des DemoProject. GTX 1660, RelWithDebInfo, 1244 × 720, unbegrenzte Bildrate. In Level 3 standen 500 Drachen und 500 Autos still. Die Start- und Fernkamera sind im [LOD-Test](MESHLET_MESHSHADER.md) beschrieben.

Die GI blieb auf „Hoch“ mit Radiance Cascades, 0,25 m Abstand, 128.000 Strahlen Budget und 10 m Reichweite des Surface Cache. LOD, Verdeckungsprüfung, TAA, 2× MSAA, SSR, GTAO und Kontaktschatten blieben eingeschaltet. Jede Kamera lieferte drei Blöcke mit je 120 Frames über `frame_stats`, jeweils nach mindestens 45 Aufwärmframes. Für den Endstand kam ein zweiter Editorlauf mit gleicher Messfolge hinzu. Die Vulkan-Validierung lief separat.

Die GI-Zeit ist der Median der pro Frame addierten GPU-Zeiten für `SurfaceCacheRegister`, `SurfaceCacheRayTrace`, `SurfaceCacheResolve`, `RadianceCascades`, beide Blur-Pässe und `RadianceCascadesUpsample`. Unterabschnitte wie Merge sind im jeweiligen Hauptpass enthalten. FPS ergeben sich aus 1000 geteilt durch die mittlere Framezeit. Die GPU-Zeiten stammen aus `series.gpuPassMs`. Die GPU-Last schwankte auch bei unveränderten Pässen. So dauerte der Hauptdurchgang für opake Geometrie in der Startansicht je Lauf im Median 3,01 bis 3,55 ms.

## Einzelne Versuche

Alle Zeitangaben in Millisekunden. Jeder Versuch baut auf dem zuletzt übernommenen Stand auf. Die vier verworfenen Varianten wurden vor dem folgenden Versuch entfernt.

| Änderung | GI Start | FPS Start | GI Ferne | FPS Ferne | Entscheidung |
|---|---:|---:|---:|---:|---|
| Ausgangspunkt | 9,28 | 54,58 | 2,58 | 97,45 | Vergleich |
| Blattdaten im BVH-Stack speichern | 10,24 | 52,40 | 2,91 | 85,76 | Verworfen |
| Richtungsindizes vereinfachen und leere Elternrichtungen früher prüfen | 9,88 | 53,37 | 2,58 | 93,81 | Verworfen |
| Nahen Treffer und freien Himmel in einer Suche prüfen | 9,93 | 53,29 | 2,59 | 93,00 | Verworfen |
| Nachbardaten für 128 Richtungen gemeinsam laden | 9,09 | 55,49 | 2,45 | 96,51 | Übernommen |
| Spezialisierte Shader für rein opake Szenengeometrie | 9,09 | 55,45 | 2,40 | 93,71 | Übernommen |
| Nächsten BVH-Knoten im Register halten | 9,64 | 54,12 | 2,49 | 90,91 | Verworfen |
| Strahlenzahl einmal pro Dispatch berechnen | 9,13 | 56,02 | 2,38 | 98,82 | Übernommen |
| Endstand wiederholt | 8,87 | 57,57 | 2,38 | 98,98 | Kontrolle |

## Vergleich mit beiden Endläufen

| Messwert | Start vorher | Start nachher | Ferne vorher | Ferne nachher |
|---|---:|---:|---:|---:|
| Frames | 360 | 720 | 360 | 720 |
| FPS | 54,58 | 56,79 | 97,45 | 98,90 |
| GPU gesamt, Median | 17,06 | 16,87 | 7,44 | 7,13 |
| GI gesamt, Median | 9,28 | 8,95 | 2,58 | 2,38 |
| GI gesamt, 95. Perzentil | 12,47 | 9,72 | 3,01 | 2,72 |
| Surface Cache, Median | 2,60 | 2,69 | 1,12 | 1,07 |
| Kaskaden zusammenführen, Median | 1,26 | 0,74 | 0,29 | 0,16 |

Der Surface Cache allein war am Start um 0,09 ms langsamer und in der Ferne um 0,05 ms schneller als am Ausgangspunkt. Die Variante für opake Szenen senkte seine Zeit gegenüber dem direkt vorhergehenden Schritt in beiden Ansichten. Der neue Zähler vermeidet bis zu 119.808 konkurrierende Additionen bei diesem Budget. Für ihn allein ist kein stabiler Laufzeitgewinn belegt.

## Bild und Korrektheit

Jede Gruppe verarbeitet weiter alle 128 Richtungen ihres Ausschnitts einer Probe. Nur die acht gemeinsamen Nachbarn werden einmal geladen. Jede Richtung berechnet ihre Sichtbarkeit selbst. Die Gewichte und die Reihenfolge der Summation bleiben erhalten.

Die opaken Varianten werden nur nach Prüfung aller hochgeladenen Instanzen gewählt. Bei UV-Masken, Boxprojektion, vollständig ausgeschnittenen Instanzen oder fehlender Spezialpipeline bleibt der allgemeine Shader aktiv. Ein Teilupdate kann den schnellen Pfad deaktivieren. Zum Aktivieren ist ein vollständiger Upload erforderlich.

Kameras, Einstellungen, sichtbare Proxys, LOD-Dreiecke, Instancing und Opaque-Draws stimmten überein. Mit aktiver GI und TAA betrug die mittlere absolute Abweichung der sechs Bildpaare pro Kamera 0,120 am Start und 0,059 in der Ferne je RGB-Kanal auf einer Skala von 0 bis 255. Zwei Aufnahmen desselben Ausgangsstands weichen ebenfalls voneinander ab. Der Sichtvergleich zeigte keine erkennbare Verschlechterung. Die Aufnahmen belegen keine Pixelgleichheit oder Gleichwertigkeit für bewegte Kameras.

## Room 2 im beleuchteten Innenraum

Die ursprüngliche Startposition lag hinter einer Wand. Für den Innenvergleich stand die Kamera in einer separaten Kopie der Szene mit allen 99 Entitäten bei (3,10 / 1,65 / −15,55), Yaw −130°, Pitch −8°, Sichtfeld 60°. Die Projektdateien blieben unverändert. „Bewegt“ verwendet das ursprüngliche CubeShuttle-Skript. Für den Bildvergleich „Still“ stand der Würfel bei x = 5,64 mit Geschwindigkeit 0. Die Beleuchtung blieb gleich.

Pro Variante und Ansicht wurden über MCP nach dem Aufwärmen drei Serien zu 120 Frames aufgezeichnet. Zuerst lief die optimierte Fassung. Der Referenzlauf verwendete die Shader und die Dispatch-Logik von Surface Cache und Radiance Cascades aus `3677128`. Die neuen Header und Instanzmetadaten blieben erhalten, die Initialisierung war auf die ursprünglichen Pipelines begrenzt.

| Messwert | Bewegt vorher | Bewegt nachher | Still vorher | Still nachher |
|---|---:|---:|---:|---:|
| FPS | 78,14 | 74,27 | 76,79 | 76,19 |
| GPU gesamt, Median (ms) | 11,88 | 12,44 | 11,58 | 11,90 |
| GI gesamt, Median (ms) | 4,21 | 4,21 | 4,19 | 4,22 |
| GI gesamt, 95. Perzentil (ms) | 4,61 | 4,44 | 4,62 | 8,24 |
| Surface Cache, Median (ms) | 0,26 | 0,25 | 0,26 | 0,27 |
| Kaskaden zusammenführen, Median (ms) | 0,38 | 0,23 | 0,38 | 0,23 |
| Strahlen der Kaskaden, Median (ms) | 1,91 | 2,03 | 1,89 | 1,99 |

Das Zusammenführen sparte 0,15 ms. Die Strahlenberechnung dauerte in beiden Ansichten länger. Für die GI insgesamt war im Innenraum kein Gewinn messbar. Bei bewegtem Würfel sank die Bildrate um rund 5 % bei gleichem GI-Median. Im Stand traten höhere GI-Spitzen auf. Die Messungen erlauben keine eindeutige Zuordnung der FPS-Differenz zur GI.

Im Stand lag die mittlere absolute Abweichung je RGB-Kanal bei 0,853 von 255, zwischen Aufnahmen des Referenzstands bei 1,006. Der Sichtvergleich zeigte keine erkennbare Verschlechterung. Die Bewegung des Würfels war zwischen den Läufen nicht synchronisiert, daher entfällt dort der Pixelvergleich.

## Technische Prüfung

Alle 756 Tests von `krom_tests` sowie `krom_build_tools_tests`, `krom_engine_paths_tests` und `krom_sdk_abi_tests` liefen erfolgreich. Die geprüften Vulkan-Protokolle enthielten keine Validierungsfehler oder -warnungen. Nach dem Referenzlauf wurde der optimierte Vulkan-Editor wieder für das normale DemoProject gebaut.
