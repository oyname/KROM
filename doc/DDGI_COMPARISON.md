# DDGI im Integrationsbranch

DDGI ist ein experimentelles Desktop-Add-on. Die Standardkonfiguration lässt es ausgeschaltet. Zum Test den vorhandenen Vulkan-Build mit `-DKROM_WITH_DDGI=ON` konfigurieren und Editor sowie Runtime neu bauen. Scene BVH und Surface Cache müssen aktiviert sein. Unter den GI-Projekteinstellungen den Anbieter auswählen. Die Projektdatei speichert `settings.rendering.giGather` als `cascades`, `screen_probes` oder `ddgi`. Ein erfolgreicher DDGI-Start meldet `DDGI: ready, 2048 probes, 32 rays per probe`. Bei einem Rückfall auf Screen Probes ist der Messlauf ungültig.

## Umsetzung

Der Host registriert das Add-on am Surface Cache. Ein Wechsel verwirft den bisherigen Verlauf und ändert die Rendergraph-Revision. DDGI legt seine GPU-Ressourcen erst bei aktiver Auswahl an. Zwei Ansichten haben getrennte Puffer. Der Engine-Kern und Forward+ enthalten keine DDGI-Logik. Die Zusammenführung mit dem WebGPU-Branch liefert keinen DDGI-Browserpfad.

Das Gitter umfasst 16 × 8 × 16 weltfeste Proben mit einer Welteinheit Abstand. Jede Probe integriert 32 Richtungen pro Bild über acht versetzte Muster. Sechs Richtungswerte und zwei Distanzmomente je Richtung approximieren Beleuchtung und Sichtbarkeit. Der Shader prüft beim Verschieben des Gitters die Weltkoordinaten der gespeicherten Zellen.

Die ursprüngliche Gewichtung erzeugte dunkle Punkte auf ebenen Flächen. Der Abstand zur Oberflächenebene und eine weichere Sichtbarkeitsgewichtung mildern sie. Nach acht Bildern begrenzt der Shader starke einzelne Helligkeitsspitzen relativ zum bisherigen Licht. Ein zweiter zeitlicher Filter pro Probe dämpft periodische Schwankungen. Risiken sind Lichtdurchtritt, gedämpfte helle Reflexe und eine verzögerte Reaktion auf Lichtwechsel. Die 65.536 primären Probenstrahlen je Bild kommen zur gemeinsamen Cache-Arbeit hinzu. Die Verfahren haben verschiedene interne Strahlbudgets.

## Bildprüfung auf Vulkan

Room 2, 960 × 540, 60 Simulationsschritte pro Sekunde, GI und SSR aktiv. Nach 360 Aufwärmbildern beginnen alle sechs Folgen bei Simulationsbild 379. Je 120 Bilder zeigen Ruhe, langsame Fahrt, Stopp und Würfelbewegung. Die zweite Bodenvariante verwendet das weiße Material. Die Werte stammen aus `tests/gallery_stability.py` und `tests/gallery_room_tiles.py`. Kleinere Werte bedeuten geringere zeitliche Änderungen im Messbereich. Sie erfassen keine ortsfesten Flecken.

| Anbieter | Weißer Boden nach Stopp, mittlere absolute Änderung | Weiße Wand bei Würfelbewegung, maximaler Kachelsprung | Weißer Boden, P99 | Steinboden, P99 |
|---|---:|---:|---:|---:|
| Radiance Cascades | 0,02852 | 0,565 | 0,797 | 0,497 |
| Screen Probes | 0,00798 | 0,299 | 0,902 | 0,559 |
| DDGI | 0,01252 | 0,953 | 0,198 | 0,065 |

Die Kachelwerte messen Änderungen des RGB-Mittels von 16 × 16 Pixeln zwischen aufeinanderfolgenden Bildern auf einer 8-Bit-Skala während der Würfelbewegung. Ohne die zweite Glättung lag der DDGI-Wert am weißen Boden nach dem Stopp bei 0,11938. Der größte gemessene Ausschlag auf der weißen Wand bleibt bei DDGI höher. Sichtbar bleiben ein dunkler Bereich am Wandfuß und rechts am Durchgang stellenweise eckige Helligkeitsübergänge. Auf der roten Fläche gibt es auch bei Radiance Cascades dunkle Sprenkel. Die Ursache ist offen.

Eine Freigabe erfordert noch die gleichen Bildfolgen unter DirectX 11, die Prüfung bewegter Reflexionen und eine direkte Sichtprüfung von Level 3 mit identischer Kamerafahrt. Unter Linux wurde ausschließlich Vulkan gemessen.

## Level 3

GTX 1660 SUPER, Linux, Vulkan, separate Runtime mit ausgeblendetem Fenster und unbegrenzter Bildrate. Temporäre Testkopie mit 1.000 Objekten im SingleLoop-Modus. GI High, Reichweite 10, Stärke 1, MSAA 2×, TAA, GTAO, SSR und Kontaktschatten. Identisches Testprofil für alle drei Anbieter. Messung über 300 Bildintervalle nach 120 Aufwärmbildern und abgeschlossener Shader-Kompilierung. Ein Durchgang je Kombination liefert eine Momentaufnahme. P95 bezeichnet das 95. Perzentil der Bildzeit.

| Anbieter | 720p FPS | 720p P95 in ms | 1080p FPS | 1080p P95 in ms |
|---|---:|---:|---:|---:|
| Radiance Cascades | 76,54 | 22,795 | 43,62 | 30,148 |
| Screen Probes | 74,77 | 22,928 | 42,31 | 34,127 |
| DDGI | 99,17 | 18,687 | 60,72 | 25,918 |

Der letzte 1080p-Lauf mit Radiance Cascades wurde nach einem Prozessabbruch einzeln wiederholt. Während des Starts lief noch ein CPU-Build. Der frühere Durchgang ergab 43,59 FPS. Die Messwerte gelten für das lokale Release-Testprofil. Sie sind keine Zusage für andere Szenen, den Editor oder Windows.

## Nachtrag zur Kachelbildung in Room 2

Die obigen Messwerte stammen aus der ersten DDGI-Version. In der gespeicherten Editoransicht mit Blick auf die dunkle Wand rechts neben der Tür war das Raster besonders deutlich. Im Fernbereich und bei fehlender Probenabdeckung übernahm DDGI den Anzeigewert einer einzelnen Cache-Zelle. DDGI interpoliert dort jetzt vier Werte auf der Tangentialebene. Die bereits von Radiance Cascades verwendete Prüfung von Abstand und Normalenrichtung verhindert, dass benachbarte, getrennte Wandflächen ungeprüft vermischt werden. Fehlende Beiträge werden aus der Gewichtssumme entfernt.

Vulkan, GTX 1660 SUPER, isolierter Editor, 1244 × 759, MSAA 2×, lokale Schatten 2048, Sonne 1024. Kamera bei (−5,92602, 1,23777, −16,2198), Pitch −0,750026°, Yaw −518,872°. Sechs Aufnahmen in Ruhe, danach 20 Kameraschritte um je 0,015 entlang X mit einer Aufnahme nach jedem vierten Schritt und acht Bilder nach dem Stopp. Kein fester Zeitschritt. Im Wandbereich ab Pixel (540, 220) mit 640 × 200 Pixeln wurde je Spaltenpaar der absolute Unterschied im Rotkanal über alle Zeilen gemittelt. Das Maximum sank im letzten Standbild von 8,87 auf 0,315 Stufen und nach dem Stopp von 8,71 auf 0,58. Die mittlere absolute RGB-Änderung zwischen aufeinanderfolgenden Aufnahmen nach dem Stopp sank von 0,0946 auf 0,0578 Stufen.

Die Medianwerte aus jeweils drei Messfenstern von drei Sekunden über den MCP-Bildzähler lagen vor der Korrektur bei 130,0 und im Wiederholungslauf bei 125,0 Bildern/s. Mit der Interpolation waren es 118,8 Bilder/s. Dies sind Editorwerte für Room 2. Die Vorgabe gleichbleibender Leistung ist hier nicht erfüllt. DDGI bleibt experimentell und standardmäßig ausgeschaltet. DirectX 11, bewegte Objekte, Reflexionen und ein erneuter Level-3-Vergleich mit diesem Filter stehen aus.
