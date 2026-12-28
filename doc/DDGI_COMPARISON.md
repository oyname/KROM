# DDGI im Integrationsbranch

DDGI ist ein experimentelles Desktop-Add-on. Die Standardkonfiguration lässt es ausgeschaltet. Zum Test den vorhandenen Vulkan-Build mit `-DKROM_WITH_DDGI=ON` konfigurieren und Editor sowie Runtime neu bauen. Scene BVH und Surface Cache müssen aktiviert sein. Unter den GI-Projekteinstellungen den Anbieter auswählen. Die Projektdatei speichert `settings.rendering.giGather` als `cascades`, `screen_probes`, `ddgi` oder `screen_probes_ddgi`. Ein erfolgreicher DDGI-Start meldet `DDGI: ready, 2048 probes, 32 rays per probe`. Bei einem Rückfall auf Screen Probes ist der Messlauf ungültig.

## Umsetzung

Der Host registriert das Add-on am Surface Cache. Ein Wechsel verwirft den bisherigen Verlauf und ändert die Rendergraph-Revision. DDGI legt seine GPU-Ressourcen erst bei aktiver Auswahl an. Zwei Ansichten haben getrennte Puffer. Der Engine-Kern und Forward+ enthalten keine DDGI-Logik. Die Zusammenführung mit dem WebGPU-Branch liefert keinen DDGI-Browserpfad.

Das Standardgitter umfasst 16 × 8 × 16 weltfeste Proben mit einer Welteinheit Abstand. Jede Probe integriert 32 Richtungen pro Bild über acht versetzte Muster. Sechs Richtungswerte und zwei Distanzmomente je Richtung approximieren Beleuchtung und Sichtbarkeit. Der Shader prüft beim Verschieben des Gitters die Weltkoordinaten der gespeicherten Zellen.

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

## Test mit leuchtendem Würfel

Mit dem optionalen Schalter `KROM_DDGI_FORWARD_GRID=1` verwendet DDGI ein weiter in Blickrichtung liegendes Gitter. Die Position der einzelnen Proben bleibt in Weltkoordinaten fest. Der horizontale Abstand beträgt 1,25 Welteinheiten, der vertikale weiterhin 1. Die sechs Richtungswerte werden für die Anzeige mit bis zu vier Nachbarn entlang der jeweiligen Ebene geglättet. Die Distanzwerte schätzen die Sichtbarkeit zwischen den Proben. Der Filter speist seine Ergebnisse nicht in die Strahlberechnung zurück. Die Begrenzung einzelner heller Treffer ist weniger streng. Die Anzahl der Primärstrahlen pro Gitter bleibt bei 65.536.

Zum Testen in einem Build mit DDGI aus dem Integrationsverzeichnis starten und als GI-Verfahren DDGI wählen.

```sh
KROM_DDGI_FORWARD_GRID=1 ./out/linux/bin/krom_editor_vulkan
```

Der Schalter ist standardmäßig aus. Der Editor meldet bei Aktivierung `DDGI: experimental forward grid enabled`.

In der lokalen Testkopie von Room 2 stand „wuerfel Kopie“ bei (−5,71, 1,32, −18,91) mit dpad_rot.mat und Emissionsstärke 100. Das unterscheidet diese Szene von der früheren Aufnahme mit rotem Material. Die zweite Kamera stand bei (4,15572, 2,12615, −14,6295), Pitch −5°, Yaw −242,122°. Vulkan, GTX 1660 SUPER, 1244 × 759, MSAA 2×, Schatten 1024 und 2048. Sechs Aufnahmen in Ruhe, 20 horizontale Kameraschritte um je 0,015 mit einer Aufnahme nach jedem vierten Schritt und acht Bilder nach dem Stopp. Die Zeitabstände sind nicht exakt synchronisiert. Die Messfläche auf der weißen Wand beginnt bei (545, 300) und ist 198 × 112 Pixel groß.

| DDGI | Mittlere absolute RGB-Änderung nach Stopp, 8 Bit | Editorbilder/s, Median dreier 3-s-Fenster |
|---|---:|---:|
| Bisheriges Gitter | 5,22 | 116,1 |
| Testgitter | 0,12 | 116,4 |

Der FPS-Abstand liegt innerhalb der Messstreuung. Diese Messung gilt nur für die Editoransicht. Die beiden Varianten verteilen das Licht sichtbar unterschiedlich. Ein breiter heller Übergang bleibt bestehen. Die Kontrolle ohne Emission diente nur zur Eingrenzung des Problems. Das Material blieb im Projekt unverändert. Die Freigabe steht aus, insbesondere für DirectX 11, bewegte Objekte, Reflexionen, Drehungen und die Ränder des Gitters. Die Skripte für Spieler und Würfel waren im isolierten Editorlauf nicht aktiv.

## Hybridversuch mit DDGI und Bildschirmproben

Im Build mit `KROM_WITH_DDGI=ON` den Editor wie folgt starten und DDGI auswählen.

```sh
KROM_DDGI_HYBRID=1 ./out/linux/bin/krom_editor_vulkan
```

Der Versuch ist standardmäßig aus. Er aktiviert das Testgitter automatisch. Am Rand und außerhalb des Gitters ergänzen Bildschirmproben das Licht. Bei fehlender Abdeckung hilft der Surface Cache. Die Bildschirmproben übernehmen frühere Werte derselben Kachel nur bei ähnlicher Position und Normale. Eine Reprojektion bei Kamerabewegungen fehlt.

Bei 1244 × 672 sind es bis zu 1456 zusätzliche Proben mit je 16 Strahlen. Himmel und der innere Gitterbereich werden übersprungen. Die Obergrenze beträgt 23 296 zusätzliche Primärstrahlen neben den 65 536 des Gitters. Die Zahl der tatsächlich aktiven Proben wurde nicht erfasst.

Vulkan, GTX 1660 SUPER, Release-Editor, 1244 × 672, GI High, MSAA 2×, TAA, GTAO und SSR. Je Szene und Modus ein Durchgang mit sieben Sekunden Aufwärmzeit und drei Messfenstern von je drei Sekunden. FPS als Median. Sechs Aufnahmen in Ruhe, 20 seitliche Kameraschritte um je 0,015 mit einer Aufnahme nach jedem vierten Schritt und acht Aufnahmen nach Stopp. Δ bezeichnet die mittlere absolute Änderung pro RGB-Kanal (0 bis 255) zwischen aufeinanderfolgenden Aufnahmen nach dem Stopp. Messfelder auf der Kugel (120 × 96 ab 403, 382) und an der Wand (150 × 104 ab 553, 278).

| Verfahren | Auto FPS | Room 2 FPS | Δ Kugel | Δ Wand |
|---|---:|---:|---:|---:|
| Radiance Cascades | 96,34 | 102,69 | 0,0443 | 0,1380 |
| Screen Probes | 96,22 | 96,37 | 0,0192 | 0,2065 |
| DDGI | 126,36 | 122,55 | 0,0594 | 6,3072 |
| DDGI Testgitter | 130,27 | 125,49 | 0,0669 | 0,0363 |
| Hybrid mit 8 Strahlen (separater Versuch) | 125,72 | 122,72 | 0,0518 | 0,0366 |
| Hybrid mit 16 Strahlen | 125,00 | 131,59 | 0,0440 | 0,0847 |

Die großen Stufen auf der Kugel verschwinden im Hybridversuch weitgehend. Ein schmaler Rand bleibt sichtbar. Boden und Schatten ändern ihre Helligkeit. In Room 2 bleibt der helle Streifen an der Wand bestehen. Dort schwankten die Hybridmessungen zwischen 119,7 und 134,5 FPS. Ein Gewinn gegenüber dem Testgitter lässt sich daraus nicht sicher ableiten. Im Auto-Test sank der Median gegenüber dem Testgitter um 4 %. Die Aufnahmezeitpunkte waren nicht exakt synchronisiert. Die Freigabe bleibt offen. DirectX 11, kontrolliert bewegte Objekte, Reflexionen bei Bewegung, Kameradrehungen und große gleichmäßige Böden sind noch zu prüfen.

### Adaptive Aktualisierung außerhalb des Sichtfelds

Zusätzlich zu `KROM_DDGI_HYBRID=1` aktiviert `KROM_DDGI_THROTTLE_OFFSCREEN=1` den separaten Versuch. Ab 16 Aktualisierungen dürfen Gitterpunkte außerhalb der seitlichen Frustumebenen zwei von drei Bildern auslassen. Der Sicherheitsabstand berücksichtigt Interpolation, Nachbarfilter und Oberflächenversatz. Bei einem neuen Zellenschlüssel beginnt die volle Aktualisierung sofort. Drei als Schrittweite erhält alle acht Richtungsphasen.

Im Vulkan-Prototyp mit obigem Messablauf lag der Median beim Auto bei 125,96 statt 125,00 FPS und in Room 2 bei 133,41 statt 131,59 FPS. Die Messfenster überlappen sich in beiden Szenen. Ein Geschwindigkeitsgewinn ist nicht belegt. Δ nach Stopp sank an der Kugel von 0,0440 auf 0,0428 und an der Wand von 0,0847 auf 0,0591. In Ruhe stieg Δ der Kugel von 0,0212 auf 0,0225. Der helle Wandbereich bleibt bestehen. Vor einer Freigabe sind insbesondere schnelle Drehungen bei Lichtwechseln zu prüfen, da bisher verdeckte Gitterpunkte ältere Lichtwerte enthalten können. Die oben genannten offenen Bildprüfungen gelten weiterhin.

### Ansatz für einen Vergleich mit Radiance Cascades

KROM ordnet die Treffer seiner Bildschirmstrahlen nach Entfernung in vier Kaskaden ein. DDGI speichert bereits über Richtungen integrierte Bestrahlungsstärke pro Achse. Diese Werte können die richtungsabhängigen Strahldichten beim Zusammenführen der Kaskaden nicht direkt ersetzen. Für einen Versuch bieten sich kleine helle Emitter an. Zunächst ließen sich die Auswahl von Emittern und die Richtungsabtastung aus RC prüfen. Dabei muss die Gewichtung den geänderten Abtastwahrscheinlichkeiten folgen, damit die gleiche Lichtenergie nicht zweimal eingeht. Für diese Kombination liegen noch keine Messungen vor.

### Level 3 mit rotierenden Objekten

Die Spielansicht zeigt 500 Drachen, 500 Autos, 240 UV-Varianten und Modus 2. In einer Testkopie wurde der durch die Taste 2 gewählte SingleLoop direkt gestartet. Für die Bildreihe blieben die Objekte fünf Aufnahmen stehen, drehten sich in 16 Schritten zu 10 ms Simulationszeit und standen dann weitere sechs Aufnahmen still. Die zeitlichen Filter liefen zwischen den Aufnahmen weiter. Die GPU-Messung lief danach mit kontinuierlicher Rotation und normaler Zeitschrittweite. Die Skripte des Originalprojekts blieben unverändert.

Der experimentelle Schalter `KROM_DDGI_STABLE_EDGES=1` wirkt nur zusammen mit `KROM_DDGI_HYBRID=1`. Neue Bildschirmproben erhalten ihr Gewicht schrittweise über acht Aktualisierungen. Bei geringer Abdeckung prüft der Shader vier Tiefenwerte im Abstand von vier Pixeln und mischt an Konturen vor dem Himmel die Umgebungsbeleuchtung bei. Eine frühe Version ohne diese Tiefenprüfung erzeugte Lichtflecken hinter der Kugel und wurde verworfen.

GTX 1660 SUPER, Vulkan, 1244 × 672, MSAA 2×, TAA, SSR, adaptive Gitteraktualisierung. GPU-Zeiten als Median aus fünf 60-Bild-Fenstern. Die DDGI-Zeit enthält nur den DDGI-Pass. Weitere GI-Kosten fallen beispielsweise im Surface Cache an.

| Variante | GPU gesamt | DDGI-Pass | Kurze Helligkeitssprünge je Drehschritt |
|---|---:|---:|---:|
| Hybrid bisher | 9,30 ms | 0,89 ms | 329 |
| Hybrid mit Kantenschutz | 9,31 ms | 0,90 ms | 309 |
| GI aus | 5,89 ms | – | 300 |

Gezählt wurden Pixel mit zwei entgegengesetzten Helligkeitsänderungen von jeweils über 20 auf einer Skala bis 255 in drei aufeinanderfolgenden Aufnahmen. Die Auswahl beschränkt sich auf überwiegend dunkle oder wenig blaue Pixel im Bereich der Modelle, ohne HUD und zentrale Kugel. Diese Zahl erfasst auch echte Bewegung. Sie ist kein isoliertes Maß für Flimmern.

Keine Freigabe. Die hellen Ränder und zeitlichen Schwankungen sind noch sichtbar. Die Aufnahmen zeigen auch ohne GI helle Konturen. Der helle Wandbereich in Room 2 bleibt bestehen. Die getrennten Editorläufe am Auto und in Room 2 erreichten mit dem Versuch 120 und 119 FPS gegenüber zuvor 126 und 133 FPS. Diese Werte wurden zu unterschiedlichen Zeitpunkten ermittelt. Ein gleichbleibendes Leistungsniveau ist nicht nachgewiesen. DirectX 11, längere Kamerafahrten im laufenden Spiel und die isolierte Prüfung der Reflexionen stehen aus.

## Screen Probes mit DDGI als zusätzlichem Lichtcache

Unter Projekt → Projekt-Einstellungen → Rendering → Globale Beleuchtung (GI) → GI-Verfahren den Eintrag **Screen Probes + DDGI (experimental)** wählen. Die Projektdatei speichert `screen_probes_ddgi`. Der Modus benötigt keine Umgebungsvariable. Die bisherigen DDGI-Schalter gelten weiterhin ausschließlich für `ddgi`. Qualitätsstufe und Verlauf der Screen Probes bleiben einstellbar. Das Log meldet `DDGI: screen probes with world-space hit cache enabled`.

Screen Probes übernehmen die Platzierung, Strahlerzeugung, Verfolgung der ersten Treffer, Filterung und Bildrekonstruktion. An einem Treffer darf ein zeitlich geglättetes DDGI-Gitter die indirekte diffuse Beleuchtung ergänzen. Das Gewicht fällt mit zunehmender Stichprobenzahl im Surface Cache auf null. Auch an den Gittergrenzen, bei jungen Gitterproben und geringer Sichtbarkeit sinkt es. Emission, direkte Beleuchtung und Sichtbarkeit des Himmels bleiben im bisherigen Pfad. Ein Strahl ohne Treffer liest kein DDGI. Fehlende Ressourcen führen zum normalen Screen-Probes-Verfahren.

Nach acht Aktualisierungen berechnet der Shader pro Bild ein Drittel der eingespielten Gitterproben neu. Bei 2.048 Proben mit je 32 Strahlen sind das im Mittel etwa 21.845 Primärstrahlen. Das Budget des Surface Cache sinkt um bis zu 21.846 Strahlen, maximal um ein Drittel. Der Start, neu sichtbare Gitterzellen und kleine Budgets können die kombinierte Strahlenzahl über das bisherige Budget heben. Die Anzahl der Screen-Probe-Strahlen bleibt unverändert.

### Vulkan-Vergleich auf GTX 1660 SUPER

1244 × 672, GI High, Schnellmodus, 2× MSAA, TAA und SSR. Level 3 lief im Spielmodus mit 500 Drachen, 500 Autos und 240 UV-Varianten. Die isolierte Skriptkopie aktiviert den Modus der Taste 2 direkt. Fünf Aufnahmen bei Ruhe, 16 Drehschritte mit je 10 ms Simulationszeit und sechs Aufnahmen nach Stopp. Anschließend kontinuierliche Drehung für fünf GPU-Messfenster mit je 60 Bildern. In den beiden anderen Szenen gilt der oben beschriebene Kameratest mit drei FPS-Messfenstern.

| Messung | Screen Probes | Screen Probes + DDGI |
|---|---:|---:|
| Level 3, GPU-Median | 11,93 ms | 11,44 ms |
| Level 3, Bereich der fünf GPU-Messfenster | 11,26–13,29 ms | 10,77–12,24 ms |
| Level 3, kurze Helligkeitssprünge je Drehschritt | 327 | 319 |
| Auto, Median in FPS | 102,93 | 96,13 |
| Room 2, Median in FPS | 101,51 | 94,40 |
| Kugel, Δ nach Stopp | 0,0184 | 0,0202 |
| Wand, Δ nach Stopp | 0,1475 | 0,3158 |

Der erste Lauf ohne Aufteilung des Strahlenbudgets ergab 12,07 ms in Level 3. Die Messbereiche überschneiden sich. Helle Kanten in Bewegung bleiben sichtbar. Die Zählung kurzer Helligkeitssprünge erfasst auch tatsächliche Bewegung. In Room 2 steigt die zeitliche Änderung an der Wand und die Editorbildrate fällt in beiden Kameratests. Das Verfahren bleibt experimentell und standardmäßig aus. Ausstehend sind DirectX 11, längere Kamerafahrten bei gleichzeitiger Objektbewegung, große einfarbige Bodenflächen und eine getrennte Prüfung der Reflexionen.

## Doppelte Probendichte je Achse, 28. Dezember 2026

Zum Test vor dem Editorstart `KROM_DDGI_DENSITY=2` setzen und DDGI auswählen. Der Start muss 16.384 Proben melden. Ohne Variable oder mit `1` bleibt die ursprüngliche Dichte aktiv. Die Option gilt auch für das Gitter in den Hybridpfaden. Die Bildmessungen verwenden ausschließlich DDGI ohne Hybrid und ohne vorwärts verschobenes Gitter.

Bei gleicher nominaler Abdeckung sinkt der Abstand auf 0,5 Welteinheiten. Die Verschiebung des Abtastpunkts an Oberflächen und die Gewichtung an der Oberflächenebene skalieren mit der Zellgröße. Die Strahllänge bleibt unverändert. 32 × 16 × 32 Proben mit je 32 Richtungen ergeben 524.288 statt 65.536 Richtungen pro Vollaktualisierung. Die beiden Gitterpuffer pro Ansicht belegen zusammen 6,5 statt 0,8125 MiB.

GTX 1660 SUPER, Linux, Vulkan, Release, 1244 × 672, 2× MSAA, TAA, SSR und GI. Die Editorwerte sind Mediane aus drei Zeitfenstern zu je drei Sekunden. Die Kamera ruht für sechs Aufnahmen, fährt 20 Schritte und stoppt für acht Aufnahmen. Während der Fahrt wurde jeder vierte Schritt gespeichert. Nach einem abgebrochenen Szenenwechsel wurde die dichte Autoszene separat aufgenommen. Die zeitlichen Abstände der Screenshots variieren.

| Messwert | 2.048 Proben | 16.384 Proben |
|---|---:|---:|
| Room 2, FPS | 129,28 | 105,23 |
| Auto, FPS | 121,68 | 111,48 |
| Wand in Ruhe, mittlere absolute RGB-Änderung | 1,57 | 1,24 |
| Wand nach dem Stopp | 4,23 | 4,94 |
| Boden in Ruhe, Änderung der mittleren Kanalhelligkeit | 0,115 | 0,164 |
| Boden nach dem Stopp | 0,232 | 0,237 |
| Level 3, GPU gesamt in ms | 8,80 | 11,00 |
| Level 3, DDGI in ms | 0,69 | 3,01 |

Messflächen in Room 2 jeweils 150 × 104 Pixel ab (553, 278) an der Wand und (754, 435) auf dem Boden. Die Skala reicht von 0 bis 255. In Level 3 startet das Testskript Modus 2 mit je 500 Autos und Drachen. Fünf Aufnahmen in Ruhe, 16 Schritte mit 10 ms Simulationszeit und sechs Aufnahmen nach dem Stopp. GPU-Median aus fünf Messfenstern bei kontinuierlicher Drehung.

Keine Freigabe. Die weiße Wand zeigt im dichten Gitter einen zusätzlichen dunklen Fleck. Die zeitlichen Schwankungen nach dem Stopp und die GPU-Zeit steigen. Die bereits beobachteten Kacheln und das Flackern gelten weiterhin als offen. Ein Vergleich unter DirectX 11 und auf einem großen einfarbigen Boden steht aus. Der Boden in Room 2 ist strukturiert.
