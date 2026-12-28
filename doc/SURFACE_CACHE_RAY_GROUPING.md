# Surface Cache mit Radiance Cascades

## Qualitätsreferenz für die Vulkan-Vorschau

Die visuell bestätigte Einstellung verwendet Radiance Cascades, GI High, 0,25 m Probe-Abstand und ausgeschaltetes GI Fast. Die Strahlenbündelung gilt nur für sichtbare Zellen. Die folgenden Messungen mit GI Fast beschreiben einen früheren Versuch und belegen keinen FPS-Gewinn für diese Qualitätsreferenz.

Mit `-DKROM_VULKAN_GROUP_CELL_RAYS=ON` bleibt die Bündelung im jeweiligen Vulkan-Build über Neustarts aktiv. Bei einer neuen CMake-Konfiguration ist die Option standardmäßig aus. `KROM_SC_GROUP_RAYS=0` oder `1` überschreibt die Build-Einstellung für den jeweiligen Prozess. Der DirectX-11-Build übernimmt die Vulkan-Voreinstellung nicht.

Die Strahlzuordnung liegt in `shaders/surface_cache_rays.hlsl`. Beim Aufräumen wurden 36 Vulkan-Varianten von Surface Cache, RC und DDGI mit DXC kompiliert und mit spirv-val geprüft. Ihre Binärdateien waren vor und nach der Umstrukturierung identisch.

## Was die Messung zeigt

In Level 3 mit 500 Autos, 500 Drachen und Modus 2 beschleunigt das Bündeln von Zellstrahlen den GPU-Pass `SurfaceCacheRayTrace`. Vor dem Editorstart lässt sich die Testvariante mit `KROM_SC_GROUP_RAYS=1` einschalten. Ohne diese Variable gilt die Build-Einstellung. Der Schalter betrifft das Surface-Cache-Add-on und damit auch andere GI-Verfahren, die es verwenden.

Bei aktiviertem GI Fast werden von den eingestellten 128.000 Strahlen 64.000 pro Bild eingeplant. 8.000 dienen der Erkundung, 56.000 der Beleuchtung. Bei allen 38 Stichproben waren 55.563 für sichtbare und 437 für zuvor getroffene Zellen vorgesehen. Die gelesenen Zähler meldeten keine abgelehnten Zellen, Verdrängungen oder abgebrochenen Suchketten. Sie werden alle 16 Bilder aktualisiert. Der Erkundungsanteil ist aus dem Shaderbudget berechnet.

Im bisherigen Shader liegen die Strahlen einer sichtbaren Zelle nur bei vollständiger Zuteilung direkt nebeneinander. In der Testszene teilen sich typisch rund 2.900 Zellen ein rotierendes Fenster. Die Testvariante ordnet die vollständigen Reihen so um, dass die GPU meist 19 Strahlen derselben Zelle nacheinander erhält. Der Rest behält seine IDs. In der gemessenen ersten Fassung wurden auch vollständig versorgte Trefferzellen gruppiert. Die aktuelle Fassung lässt diese Strahlen in ihrer ursprünglichen Reihenfolge. Jeder logische Index, die Berechnung des Zufallsstarts und die Zuordnung zur Zelle bleiben für dieselbe Eingabeliste erhalten. Die Reihenfolge konkurrierender Schreibzugriffe kann sich verändern. Daraus folgt keine Garantie identischer Bildfolgen.

## Zeitmessung

Linux, Vulkan, Release, GTX 1660 SUPER, 1244 × 672, 2× MSAA, TAA, SSR, RC und GI Fast. Die vorherigen RC-Experimente waren aus. Die Messfenster umfassen je 60 Bilder. Angegeben sind Mediane der GPU-Zeiten in ms bei kontinuierlicher Drehung.

| Reihenfolge | Fenster | Strahlentest | Registrieren, Strahlentest und Auflösen zusammen | Gesamtes Bild |
|---|---:|---:|---:|---:|
| Erstes Paar, bisher | 9 | 1,220 | 2,044 | 10,978 |
| Erstes Paar, gruppiert | 9 | 0,920 | 1,737 | 10,516 |
| Zweites Paar, gruppiert | 10 | 0,854 | 1,661 | 9,604 |
| Zweites Paar, bisher | 10 | 1,247 | 2,155 | 11,173 |

Der Strahlentest war in diesen beiden Paaren rund 25 bzw. 32 Prozent schneller. Die Gesamtzeit schwankte auch in anderen Pässen. Ein allgemeiner FPS-Gewinn in dieser Höhe lässt sich daraus nicht ableiten.

## Bildprüfung

In Level 3 wurden fünf Ruheaufnahmen, 16 Rotationsschritte zu je 10 ms Simulationszeit und sechs Aufnahmen nach dem Anhalten verglichen. In einem maskierten Bereich stieg die mittlere Zahl kurzer Helligkeitsumkehrungen über 20 Stufen während der Drehung von 305 auf 310 und fiel nach dem Stopp von 11,2 auf 9,2. Der Messwert umfasst bewegte Konturen. Er ist kein eindeutiger Flimmernachweis.

Die drei Editoransichten nutzen GI High ohne Fast, je sechs Ruheaufnahmen, fünf Stichproben einer seitlichen Kamerafahrt und acht Aufnahmen nach dem Anhalten. Die Tabelle enthält FPS-Mediane aus drei Fenstern zu drei Sekunden und die mittlere absolute Änderung je RGB-Kanal zwischen Aufnahmen auf der Skala 0 bis 255. Die Messintervalle variieren.

| Ausschnitt | FPS bisher / gruppiert | Ruhe bisher / gruppiert | Stopp bisher / gruppiert |
|---|---:|---:|---:|
| Room 2, Wand | 103,98 / 101,61 | 0,065 / 0,068 | 0,197 / 0,171 |
| Weißer Boden in der Testkopie | 129,96 / 132,84 | 0,027 / 0,015 | 0,055 / 0,061 |
| Autoszene, Kugel | 98,89 / 97,78 | 0,023 / 0,022 | 0,039 / 0,037 |

Beim strukturierten Boden in Room 2 stieg die mittlere Änderung der Kanalhelligkeit nach dem Stopp von 0,206 auf 0,282. Der Surface Cache konnte in diesen drei Szenen laut Stichproben die sichtbaren Zellen vollständig versorgen. Dort greift die zusätzliche Bündelung vor allem bei den zuvor getroffenen Zellen. Die erfassten GPU-Zeiten dieses Passes liegen hier bereits bei etwa 0,11 bis 0,28 ms.

Keine allgemeine Freigabe. Die Bildwerte und FPS sind uneinheitlich. Der Vergleich unter DirectX 11 und die dortige Ausführung des WARP-Tests stehen aus. Die Kacheln und das Flackern bei DDGI sind hiervon unabhängig weiter offen. Die direkte DXC-Kompilierung des deaktivierten Trace-Shaders lieferte für beide Vulkan-Varianten mit und ohne Alphatest bytegleiches SPIR-V zum ursprünglichen Stand.


## Schnelle Kamerabewegungen

Bei der manuellen Vulkan-Prüfung blieben die Wandartefakte nach dem Neustart ohne Bündelung sichtbar. Mit weiterhin deaktivierter Bündelung und ausgeschaltetem GI Fast meldete der Tester eine deutlich bessere Darstellung. Das isoliert weder den Einfluss des Strahlenlimits noch den der zeitlich verteilten RC-Aktualisierung. Die parallele automatisierte Vergleichsfahrt ließ sich wegen fehlgeschlagener Schattenkarten-Allokation nicht auswerten.

Die Umsortierung der Trefferzellen entfällt vorsorglich, da dafür kein eigener Leistungsvorteil belegt war. Die Messwerte oben gelten für die erste Fassung. Der Standardpfad bleibt unverändert. Eine erneute Abnahme der eingeschränkten Variante auf Vulkan und DX11 steht aus.
