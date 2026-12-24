# Raytracing für Spiegelungen

Unter **Projekteinstellungen → Rendering → Spiegelungen → Trace** lässt sich Raytracing wählen. Das Projekt speichert `ssrRayTraced`. Die Einstellung hat Vorrang vor `ssrHiZTrace`. Ältere Projekte behalten ihren bisherigen Modus. Über MCP schaltet `render_settings_set` mit `{"ssr":true,"ssrTrace":"raytraced"}` für die Sitzung um. Zum Vergleich dienen `"linear"`, `"hiz"` und `{"ssr":false}`.

## Funktionsweise und Grenzen

* Der SSR-Pass verfolgt für ausgewählte Pixel je einen reflektierten Strahl durch die gemeinsame Scene BVH. Das läuft ohne Hardware-RT, unter DX11 in einem Pixelshader, unter Vulkan in Compute-Shadern (siehe „Strahlliste unter Vulkan“). Eine Szene ohne Alpha-Tests kann bei aktiver GI den günstigeren Shader ohne Alpha-Texturzugriffe verwenden. Ohne verfügbare BVH, Surface-Cache-Add-on oder passende Pipeline bleibt der lineare Pfad verfügbar.
* Die Sichtbarkeit folgt der Geometrie im aktuellen Frame. Der Startpunkt liegt um eine projizierte Pixelhöhe über der Fläche, um Selbsttreffer durch den Versatz der MSAA-Tiefenprobe zu vermeiden. An Kanten kann die Normale aus einem anderen MSAA-Sample stammen als die Tiefe (immer Sample 0). Solche Pixel verfolgen keinen Strahl vom falschen Ort, sie übernehmen die gefilterte Spiegelung genau eines Nachbarn im Umkreis von zwei Pixeln, auch eines diagonalen. Es ist unter allen 24 der mit der ähnlichsten Normale und Rauheit, bei Gleichstand (0,02) der nähere zur Kamera, dann der nächstgelegene Pixel. Nachbarn, deren Spiegelung zur Rauheitsgrenze hin schon ausgeblendet ist, zählen nicht. Der Kantenpixel zeigt genau das, was dieser Nachbar zeigt. Ein eigenes Mittel über die Kante hinweg würde Spiegelungen weit auseinanderliegender Flächen mischen. Der Nachbar selbst ist wie jeder Pixel gefiltert: Flächen, deren Tiefe sich um höchstens etwa 5 % oder 2 cm unterscheidet, gelten dort als eine. Ohne passenden Nachbarn bleiben Probe oder IBL stehen. Die Reichweite und Rauheitsgrenze gelten für alle Modi. Die Dicke betrifft nur die Bildschirmraumsuche.
* Ein sichtbarer Treffer nutzt die HDR-Farbe nach Prüfung von Tiefe und Blickrichtung. Am Bildrand und bei Verdeckung übernimmt die Schätzung aus mittlerer Materialfarbe, Emission und Beleuchtung. Bei GI interpoliert der Shader vier Cache-Zellen auf der Trefferebene, verwirft entfernte Anker und blendet zwischen Auflösungsstufen. Ohne GI nutzt er Materialdaten, Umgebungslicht und direkte Lichtquellen. Die Materialtabelle benötigt dabei kein GI-Gitter.
* Ein Fehlschuss lässt Probe oder IBL stehen. Die bestehenden Filter und Materialgewichte bestimmen die Stärke der Spiegelung. TAA arbeitet danach wie bisher. Es gibt keine eigene Reflexionshistorie.
* Die Schätzung außerhalb des Bildes enthält keine hochaufgelösten Texturen oder blickabhängigen Glanzlichter. Verdeckte Flächen können dunkler oder fleckig wirken. Bei fehlenden Cache-Daten ist die direkte Ersatzbeleuchtung unverschattet. Die Sichtbarkeit ist auf die Geometrie der Scene BVH begrenzt, insbesondere bei Figuren mit Skelettanimation auf die dort vorhandenen Schattenwerfer. Es gibt keine rekursiven Spiegelstrahlen.

## Bewegte Objekte und indirektes Licht

Unter **Projekteinstellungen → Rendering → Globale Beleuchtung (GI) → Bewegte Objekte empfangen GI nur** lässt sich der Beitrag bewegter Modelle zum indirekten Licht abschalten. Der Projektschlüssel `giMovingReceiversOnly` ist standardmäßig aus. Der Schalter gilt für Radiance Cascades und Screen Probes.

Bei aktivierter Option empfangen bewegte Modelle weiterhin indirektes Licht. GI-Strahlen passieren sie, sodass sie kein indirektes Licht verdecken und keine Farbe auf benachbarte Flächen übertragen. Eine neue Instanz trägt sofort zur Beleuchtung bei. Nach einer Bewegung kehrt sie nach 30 unveränderten BVH-Aktualisierungen in die GI zurück. Für Szenen mit vielen rotierenden Objekten kann das viel Zeit sparen. Bei beweglichen Türen oder großen leuchtenden Objekten kann die volle GI sichtbar besser aussehen.

Die GI erhält dafür einen zweiten, kompakten Baum über die ruhenden Instanzen. Er verwendet dieselben Instanzindizes, Mesh-Daten und Materialien wie der vollständige Baum. Solange dieselben Objekte in Bewegung bleiben, muss die Engine den kleineren Baum nicht erneut hochladen. Reflexionen und direkte Schatten verfolgen weiterhin Strahlen durch den vollständigen Baum. Die Beleuchtung eines Spiegelbilds kann sich durch die geänderte GI trotzdem ändern.

## Adaptive Abtastung

* Glatte Spiegel erhalten weiterhin einen Strahl pro Pixel. Ab einer Rauheit von 0,24 und mindestens der halben eingestellten Rauheitsgrenze kann ein Pixel die Probe links oben in seinem 2×2-Block mitnutzen. Die Tiefenwerte müssen um weniger als 1 % abweichen, die Rauheit um weniger als 0,02 und das Skalarprodukt der Normalen muss über 0,998 liegen. Unter 1 % verbleibender Stärke aus Rauheitsausblendung und Intensität entfällt der Strahl.
* Negative Konfidenz kennzeichnet ausgelassene Proben. Der separierbare Filter lässt sie bei der Normierung aus und rekonstruiert fehlende Zeilen im vertikalen Durchlauf. Ein echter Fehlschuss zählt weiterhin mit Konfidenz null in der Normierung. Bei rauen Flächen können feine Reflexionsdetails verloren gehen.
* Die Radiance Cascades vergleichen Schwerpunkt, mittlere Normale und Abdeckung jeder Probe mit dem vorigen Update im selben Weltgitter. Nach vier stabilen Updates ab 16 abgedeckten Texeln wird jeder zweite 8×4-Block verfolgt, nach zwölf ab 128 Texeln jeder vierte. Bei der Standardglättung (0,1 s) gilt das Viertel bis etwa 22 ms je Frame, bis etwa 43 ms die Hälfte, darüber die volle Rate. Ein einzelner langsamer Frame setzt die Stabilität nicht zurück. Kürzt die angepasste Halbkugel (`giAdaptiveRayDivisor` 2 oder 4) oder begrenzt der schnelle Modus eine Probe, entfällt diese Kürzung, damit nicht zweimal gespart wird. Die Blöcke wechseln pro Update. Neue oder deutlich veränderte Empfänger und Proben ohne belastbare Historie behalten die volle Rate. Die beiden Zustandsbuffer benötigen zusammen 64 KiB zusätzlich pro Ansicht. Diese GI-Optimierung gilt auch bei abgeschalteten Spiegelungen. Ein neu einfallender Lichtbeitrag auf einem stabilen Empfänger kann einzelne Blöcke verzögert erreichen.

## Messung auf der GTX 1660 (vor adaptiver Abtastung)

Vulkan, Treiber 610.88, RelWithDebInfo, unsichtbarer Editor, 1181 × 720, unbegrenzte Bildrate, 2× MSAA, TAA, GTAO und Kontaktschatten. GI auf Hoch mit Radiance Cascades, 0,25 m Abstand, 128.000 Strahlen, 0,5 m Zellen. Spiegelungen mit 10 m Reichweite, Rauheitsgrenze 0,5 und Stärke 0,82. Basis des lokalen Branches war `9b93449`.

Je Szene und Modus drei Blöcke mit je 55 Aufwärmframes und 120 Messframes über MCP `frame_stats`, `series` und `gpuPasses`. Reihenfolge Linear, Raytracing, Aus, Raytracing, Linear, Aus, Linear, Raytracing, Aus. Alle Messblöcke meldeten abgeschlossene Shader-Kompilierung. GPU gesamt ist der Median von `gpuFrameMs`, P95 dessen 95. Perzentil. Spiegelungen sind der Median der je Frame addierten Zeiten für SsrResolve, SsrTrace, SsrFilter und SsrComposite. Kosten im opaken Pass und für die gemeinsame BVH sind dort nicht enthalten. FPS ergeben sich aus 1000 geteilt durch die mittlere Framezeit.

| Szene | Modus | GPU gesamt (ms) | P95 (ms) | Spiegelungen (ms) | davon Trace (ms) | FPS |
|---|---|---:|---:|---:|---:|---:|
| Level 3 | Aus | 12,83 | 14,82 | 0 | 0 | 72,34 |
| Level 3 | Linear | 14,67 | 15,83 | 1,26 | 0,77 | 64,40 |
| Level 3 | Raytracing | 14,86 | 16,69 | 1,60 | 1,09 | 63,63 |
| Room 2 | Aus | 10,85 | 13,63 | 0 | 0 | 78,24 |
| Room 2 | Linear | 12,69 | 15,66 | 1,88 | 1,11 | 68,31 |
| Room 2 | Raytracing | 12,81 | 15,72 | 1,81 | 1,10 | 67,13 |

Die gesamte GPU-Zeit schwankt auch außerhalb der Reflexionspässe. Im bewegten Level 3 variierte die mediane GPU-Zeit zwischen den drei Raytracing-Blöcken von 14,61 bis 15,44 ms. Die Differenz von 0,19 ms zur gesamten GPU-Zeit mit Linear-SSR ist daher nur ein Anhaltspunkt. Die Reflexionspässe selbst dauerten im Median 0,34 ms länger.

## Testaufbau in einer Kopie des DemoProject

* Level 3 lief im Spielmodus mit der vorhandenen Spiegelkugel bei (0, 0, −4,25). Der StressSpawner startete im Modus PerScript mit 500 Drachen und 500 Autos. Zwei zusätzliche rotierende Quader bei (±2, 0, 0,9) hinter der Kamera am Ursprung trugen rote und türkise emittierende Materialien. Nur im Raytracing-Modus waren ihre Spiegelbilder erkennbar. Die Drehungen liefen während der Messungen weiter. Die Aufnahmen zeigen daher verschiedene Phasen.
* Für die Kamerafahrt im Szenenfenster blieben die Objekte stehen. Sechs Aufnahmen mit je 0,13 m seitlichem Kameraschritt zeigten beide Spiegelbilder durchgehend. Auch bei ausgeschalteter GI blieben beide Quader sichtbar.
* Room 2 erhielt dieselbe Kugel mit Skalierung 0,6 bei (5,7, 2,1, −13,7). Die Kamera bei (6,36, 2,37, −15,73) blickte auf die Kugel. Im Szenenfenster erschien die verdeckte Raumgeometrie. Die Interpolation milderte das zunächst deutliche Zellraster auf den Wänden.

## Vorher und nachher mit adaptiver Abtastung

Jeweils neu gebauter Stand 0bd4a39 und anschließend die optimierte Fassung, mit obigem Testprojekt und unveränderten Einstellungen. Je Szene und Build drei aufeinanderfolgende Blöcke mit je 55 Aufwärmframes und 120 Messframes, ausschließlich Raytracing. Beide Durchläufe öffneten zuerst Room 2, dann Level 3 im Spielmodus und danach Room 2 mit derselben Szenenkamera. Zeitangaben in ms. P95 bezieht sich hier auf die komplette Framezeit.

| Szene | Stand | FPS | Frame P95 | GPU gesamt | Spiegelungen | GI gesamt | davon RadianceCascades.Rays |
|---|---|---:|---:|---:|---:|---:|---:|
| Level 3 | Vorher | 57,06 | 23,41 | 16,18 | 1,68 | 7,88 | 2,51 |
| Level 3 | Nachher | 56,20 | 22,06 | 16,58 | 1,74 | 7,70 | 2,09 |
| Room 2 | Vorher | 76,76 | 19,39 | 12,28 | 1,87 | 4,04 | 1,52 |
| Room 2 | Nachher | 78,89 | 19,76 | 11,42 | 1,74 | 3,09 | 0,86 |

Der erste Basislauf vor den Umbauten mit direktem Einstieg in Level 3 ergab 64,42 bzw. 86,16 FPS. Auch innerhalb des letzten Vergleichs streuten die Blöcke deutlich. In Level 3 waren es vorher 52,33 bis 59,88 und nachher 53,95 bis 58,45 FPS. In Room 2 waren es vorher 75,94 bis 78,23 und nachher 71,72 bis 83,77 FPS. Damit ist kein allgemeiner FPS-Gewinn belegt. Der Strahlenpass der Radiance Cascades war in beiden Szenen günstiger. Die Spiegelung beider farbigen Objekte hinter der Kamera blieb in Level 3 sichtbar. Die Aufnahmen zeigen unterschiedliche Rotationsphasen.

## GI-Kaskaden mit unveränderter Abtastung

Ausgehend von `46fb51c` teilen sich je 128 Threads den Ursprung und die Normale der Probe sowie die Startadressen der acht Nachbarn. Der Merge-Shader liest deren Richtungsdaten vor den Sichtbarkeitstests. Reihenfolge der Beiträge, Strahlzahl und Reflexionsfilter bleiben gleich.

Isolierter Vulkan-Test auf der GTX 1660 mit synthetischen Eingabepuffern bei laufendem Editor. GPU-Zeitstempel pro Dispatch-Serie, zehn Aufwärmpaare und 80 Messpaare mit wechselnder Reihenfolge. Die ersten beiden Zeitspalten zeigen separate Mediane, die letzte den Median der Differenzen innerhalb der Paare. Die Messung umfasst nur RC_MERGE der drei inneren Kaskaden. Sie liefert keine Editor-FPS.

| Aktive Proben | Nachbartabelle | Vorher (ms) | Nachher (ms) | Ersparnis je Paar (ms) |
|---|---|---:|---:|---:|
| 100 % | vollständig | 1,069 | 0,912 | 0,158 |
| 25 % | vollständig | 0,283 | 0,260 | 0,024 |
| 100 % | mit Lücken | 0,764 | 0,667 | 0,093 |
| 25 % | mit Lücken | 0,216 | 0,197 | 0,020 |

Die verglichenen Ausgabepuffer von RC_CLEAR_BINS, RC_ACCUMULATE, RC_REDUCE und RC_MERGE waren in diesen vier Tests bitgleich. Für die drei anderen Pässe allein zeigte sich kein nennenswerter Zeitgewinn.

## Strahlliste unter Vulkan

Im Pixelshader laufen Strahlen in den Gruppen, in denen die Pixel gerastert werden. Einzelne spiegelnde Pixel, etwa auf Kanten kleiner Objekte oder die geteilten Proben rauer Flächen, belegen dann jeweils fast leere Gruppen. In Level 3 kosteten so wenige verstreute Pixel fast so viel wie die ganze Spiegelkugel.

Unter Vulkan sammelt der Pass deshalb zuerst die Pixel, die einen eigenen Strahl brauchen (`SsrTrace.List`), und verfolgt sie in vollen Gruppen zu 64 (`SsrTrace.Rays`). Ein Vollbild-Pass schreibt die Ergebnisse nach `SsrReflection`. Zahl, Reichweite und Berechnung der Strahlen sind dieselben wie im Pixelshader. Die Puffer belegen 12 Byte je Pixel der größten Ansicht und entstehen erst beim ersten Einsatz des Modus. Fehlt eine der Pipelines, verfolgt der Pixelshader die Strahlen wie zuvor. Das gilt auch für eine Ansicht, deren Puffer das Gerät nicht binden kann (mindestens 128 MiB je Puffer sind garantiert, das reicht für 4096 × 4096), die breiter oder höher als 65.536 Pixel ist oder für die der Speicher fehlt. Die Pixelshader werden dann beim ersten Bedarf kompiliert. Die Anforderung der Scene BVH hängt deshalb nicht an ihnen, eine gültige Compute-Pipeline genügt. Jede Shader-Variante zählt für sich, der Ausfall einer sperrt die anderen nicht. Wächst eine Ansicht, bleiben die alten Puffer bestehen, bis der aufgezeichnete Befehlspuffer abgeschickt ist. Der indirekte Dispatch verteilt die Gruppen auf Reihen zu 4096, weil Vulkan je Dimension nur 65.535 Gruppen garantiert. DX11 behält den Pixelshader, weil die Liste dort keinen belegten Gewinn brachte.

Messung auf der GTX 1660, 1301 × 683, Spielansicht, 150 m Reichweite, alle Fassungen abwechselnd im selben Editorlauf, Median in ms:

| Backend, Szene | Linear, Trace | Pixelshader, Trace | Strahlliste, Trace | GPU gesamt (Linear / Pixelshader / Strahlliste) |
|---|---:|---:|---:|---:|
| Vulkan, Level 3 | 0,36 | 0,78 | 0,44 | 5,04 / 5,51 / 4,96 |
| Vulkan, Room 2 | 0,74 | 0,65 | 0,44 | 7,52 / 7,59 / 7,34 |
| DX11, Level 3 | 0,47 | 0,61 | 0,66 | 5,39 / 5,49 / 5,72 |
| DX11, Room 2 | 0,64 | 0,59 | 0,58 | 7,80 / 7,42 / 7,31 |

Die gesamte GPU-Zeit schwankt um einige Zehntel, Unterschiede unter etwa 0,3 ms sind dort nicht belastbar.

Zum Bildvergleich rechneten beide Fassungen im selben Frame, Abweichungen über 0,002 wurden grell markiert. Über je 16 Kamerapositionen gab es in Level 3 (Vulkan und DX11) und in Room 2 (DX11) keine Markierung, in Room 2 unter Vulkan in drei Bildern je höchstens 18 Pixel.
