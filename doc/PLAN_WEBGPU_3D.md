# 3D-Bildqualität im Browser

Ziel ist ein vergleichbares Bild derselben KROM-Szene auf der GTX 1660
unter Vulkan, DX11 und Chrome mit WebGPU. Das bisherige Webprofil bleibt
für kleine Spiele verfügbar. Den Qualitätsmodus erst nach den folgenden
Vergleichen als Standard anbieten.

## Ausgangslage und Reihenfolge

Stand der Quellen bei `1655245`. Alle folgenden Pakete sind geplant.
Der [Webexport](WEBGPU.md) benutzt unter `KROM_APP_USE_WEB_PLATFORM` in
`src/app/KromWrapper.cpp` direkt `kromgpu::DrawScene` aus
`addons/webgpu/Scene.cpp`. Die normale Registrierung der Renderfunktionen
entfällt. `cmake/KromWebGPU.cmake` schaltet unter anderem Schatten, SSR,
Hi-Z und die Szenen-BVH für Emscripten aus. In `addons/webgpu/Device.cpp`
fehlen eigene Renderziele und Renderpässe außerhalb des Canvas.
Das Aktivieren einzelner CMake-Optionen reicht dafür nicht aus.

| Meilenstein | Voraussetzung | Sichtbares Ergebnis |
|---|---|---|
| B0–B3 Grundlagen | Bestehender Webexport | Vergleichbare Materialien und HDR-Beleuchtung |
| S1–S3 Schatten | B0–B3, Tiefenpass | Stabile gerichtete Schatten bis in die Ferne |
| R1–R3 Reflexionen | B0–B3, mehrere Farbausgaben | Glatte und raue Spiegelungen mit Übergang zur Umgebung |
| G1–G4 Globale Beleuchtung | B0–B3, S1, lesbare Szenentiefe, Compute und Szenen-BVH | Indirektes diffuses Licht in statischen und bewegten Szenen |
| K1 Zusammenspiel | Abgenommene Einzelpässe | Reproduzierbares Gesamtbild mit ausgewiesenem Funktionsumfang |

Zuerst die Schatten bis S2 liefern. SSR und GI anschließend unabhängig
zuschaltbar entwickeln. Für jeden Schritt einen Lauf mit ausgeschaltetem
und einen mit eingeschaltetem Effekt speichern. Alle übrigen Einstellungen
festhalten. Für die Freigabe gilt das gemeinsame Prüfverfahren am Ende.

## B0–B3 Gemeinsame Grundlage

1. **B0 Referenzszene.** Eine helle Wand, gleichmäßigen Boden, gerichtetes
   Licht, eine matte und eine metallische Kugel sowie einen texturierten
   bewegten Würfel in einem Projekt anlegen. Ein gemeinsames C++-Skript
   steuert Zeitschritt, Kamerapfad und Objektbewegung anhand der Bildnummer.
   Belichtung und Zufallsstartwert fixieren. Transformationen mitprotokollieren,
   damit dieselbe Szene in allen drei Aufnahmen zeitlich übereinstimmt.
2. **B1 Materialtreue.** In `addons/webgpu/Scene.cpp` und
   `shaders/web_forward.*.hlsl` Basisfarbe, lineare Datentexturen,
   sRGB-Dekodierung, Tangenten, Normalmaps, Rauheit, Metallanteil und Emission
   abgleichen. Mit Farbtafel, gerichteten Normalen und einem glTF-Modell
   spiegelverkehrte Achsen und doppelte Farbkonvertierung erkennen. Statische
   Geometrie in GPU-Puffern halten und Objekttransformationen separat aktualisieren.
3. **B2 Renderziele und Shader.** In `addons/webgpu/Device.cpp` Formate und
   Bindungen je Pipeline beschreiben. Zuerst ein Farbziel und ein lesbares
   Tiefenziel anlegen, danach einen reinen Tiefenpass ermöglichen. Schreiben
   und Abtasten derselben Teilressource auf getrennte Pässe verteilen. In
   `examples/webgpu_contract_quad.cpp` Farbmuster und Tiefenrampe im Folgepass
   auslesen und nach einer Größenänderung erneut prüfen.
4. **B3 HDR und Umgebung.** Im Qualitätsmodus das bisherige `lit/(1+lit)`
   und die Farbkodierung aus dem Vorwärtspass herauslösen. Lineare HDR-Werte
   über 1 erhalten. Vorberechnete diffuse und spiegelnde Umgebungsbeleuchtung
   (IBL) sowie die BRDF-Tabelle mit dem Desktop abgleichen. Tonwertkurve und
   Ausgabekodierung jeweils einmal anwenden. Mit Grautreppe, Glanzlicht und
   darüber gezeichneter UI die Werte vor und nach der Ausgabe prüfen.

Für jeden neuen Pass die HLSL-Varianten über DXC, SPIR-V und Tint nach WGSL
übersetzen. `krom_web_shaders` in `addons/webgpu/CMakeLists.txt` und die
vorgeladenen Dateien in `cmake/KromWebRuntime.cmake` gemeinsam erweitern.
Zuerst `fullscreen.vs.hlsl`, `passthrough.ps.hlsl` und eine PBR-Variante
prüfen. In `tests/test_web_shaders.py` Bindungen und Puffergrößen prüfen,
in `tests/webgpu_browser.cjs` den exportierten Pass in Chrome ausführen und
Pixel kontrollieren. Die Vulkan-Compileroptionen beibehalten.

## S1–S3 Schatten

- **S1 Eine gerichtete Lichtquelle.** Die Lichtmatrix aus
  `addons/shadow/ShadowViewBuilder.cpp` mit `BuildDirectional` übernehmen.
  Werfer und Empfänger getrennt erfassen. Auch Objekte außerhalb der Kamera
  berücksichtigen, deren Schatten ins Bild fällt. Zunächst pro Bild eine
  Tiefenkarte vollständig zeichnen. In `shaders/shadow_receiver.hlsl` die
  Projektion auf Texturkoordinaten, Y-Richtung, Tiefenbereich und Vergleich
  gegen eine ungefilterte Referenz prüfen. Nur den direkten Lichtanteil der
  betroffenen Quelle abschatten. Tiefe und Sichtbarkeitsmaske einzeln anzeigen.
- **S2 Filter und stabile Projektion.** Vergleichssampler und PCF ergänzen.
  Tiefenversatz und Normalenversatz getrennt kalibrieren. Die Projektion wie
  auf dem Desktop am Texelraster ausrichten und Platz für den Filterrand
  lassen. Erst nach bestandenen Bewegungstests die gefilterte Variante anbieten.
- **S3 Kaskaden und Silhouetten.** Frustumecken, Aufteilung und Atlas aus
  `addons/shadow/ShadowAtlasLayout.cpp` und `shaders/shadow_csm_lookup.hlsl`
  übernehmen. Kaskadenindex und Übergangsgewicht sichtbar machen. Danach
  Alpha-Ausschnitte und animierte Werfer mit `shaders/shadow_pbr.ps.hlsl`
  und `shaders/skinned_shadow.vs.hlsl` angleichen. Spot- und Punktlicht sowie
  zusätzliche Kontaktschatten jeweils separat behandeln.

### Schattentests vor jeder Freigabe

| Fall | Durchführung | Abnahme |
|---|---|---|
| Projektion und Kontakt | Würfel auf dem Boden, dünner Pfosten, schräge Platte, Licht aus zwei Richtungen | Schatten auf der richtigen Seite, Kontakt ohne Lücke, keine Streifen durch Selbstabschattung |
| Verdeckung außerhalb des Bildes | Werfer hinter den Kamerarand bewegen, Empfänger im Bild lassen, Werfer anschließend entfernen | Schatten bleibt bis zum Ende der Verdeckung erhalten und verschwindet ohne alten Abdruck |
| Filter und Raster | Kamera um Bruchteile eines Schattentexels verschieben, anhalten, Weg rückwärts fahren | Keine springende oder kriechende Kante, keine hellen Ränder oder Lichtlecks |
| Kaskaden | Mit ruhendem und bewegtem Würfel jede Grenze in beiden Richtungen queren | Keine sichtbare Naht, Helligkeitsstufe oder fremde Atlasprobe |
| Silhouette | Gelochtes Blatt vor weißer Wand, danach animiertes Mesh | Ausschnitt und Pose des Schattens stimmen im selben Bild mit dem Objekt überein |

Matrix und Sichtbarkeit anhand von `tests/test_renderer.cpp` und
`tests/test_alpha_cutout.cpp` prüfen. Im Browser feste Punkte im Licht,
im Kernschatten und außerhalb der Karte auslesen. Zusätzlich den Verlauf
der Schattenkante über die gesamte Bildfolge prüfen. Bei Fehlern den letzten
bestandenen Modus wählen, vor S1 direktes Licht ohne Schatten ausweisen.

## R1–R3 Reflexionen im Bildraum (SSR)

1. **R1 Eingaben.** Für die Variante `KROM_SSR_OUTPUT` aus
   `shaders/pbr_ssr_output.hlsl` zunächst ohne MSAA vier Farbziele gemeinsam
   schreiben. Neben HDR sind das `SsrNormalRoughness` mit kodierter Weltnormale,
   Rauheit und Gültigkeit, `SsrSpecularWeight` mit dem BRDF-Faktor und
   `SsrSpecularLight` mit dem enthaltenen spiegelnden Umgebungslicht. Vorab
   Anzahl und Bytes je Pixel gegen die Gerätelimits prüfen. Alle Kanäle sowie
   die aus der Tiefe rekonstruierte Position an einer geneigten Ebene prüfen.
2. **R2 Erst linear suchen.** Die Strahlen wie in `addons/ssr/SsrPass.hpp`
   gegen die Szenentiefe verfolgen. Trefferschritt und Fehlschläge mit
   `addons/ssr/SsrTraceCpu.hpp` und Fällen aus `tests/test_hiz.cpp` abgleichen.
   Trefferkoordinaten und Gewicht im Browser anzeigen. Am Bildrand das
   Gewicht ausblenden, bei ungültigen Pixeln und Fehlschlägen auf null setzen.
3. **R3 Filtern und zusammensetzen.** `SsrTrace`, horizontalen `SsrFilter`
   und vertikalen `SsrComposite` in getrennten Zielen vor der Tonwertkurve
   ausführen. Die bereits mit Konfidenz gespeicherte Trefferfarbe beim
   Dekodieren berücksichtigen. Für ungewichtete Strahldichte gilt
   `HDR + Konfidenz × (Trefferlicht × SsrSpecularWeight − SsrSpecularLight)`.
   Bei null Konfidenz bleibt die IBL erhalten. Hi-Z erst nach dem Vergleich
   gegen die lineare Suche ergänzen.

**Abnahme.** Einen hellen Würfel über einer Fläche mit zunehmender Rauheit
bewegen, verdecken und aus dem Bild führen. Treffer und Spiegelbild müssen
zusammenpassen. Keine doppelte Aufhellung, flackernden Randtreffer, Schlieren
oder Reflexionen über Verdeckungskanten hinweg zulassen. Einen vollständigen
Fehlschlag mit dem Bild bei ausgeschaltetem SSR vergleichen. Bei unzureichenden
Gerätelimits bleibt die Umgebungsreflexion aktiv.

## G1–G4 Globale Beleuchtung (GI)

1. **G1 Geometrie und Compute.** `krom-scene-bvh` als Voraussetzung von
   `addons/surface_cache/SurfaceCacheFeature.cpp` einbinden. Mehrere lesbare
   und beschreibbare Speicherpuffer sowie Speichertexturen je Pass unterstützen.
   Vor der Zuweisung Größen, Bindungslimits und Gesamtbedarf für BVH, Cache,
   Proben und Historie berechnen. Mit festen Teststrahlen Treffer, Entfernung
   und Normale gegen die CPU prüfen. Auch leere Szene und ungerade Bildmaße
   prüfen, damit die letzte Arbeitsgruppe keine ungültigen Zugriffe erzeugt.
2. **G2 Statischer Raum.** In `shaders/` zuerst `surface_cache_update.hlsl`
   und `surface_cache_lighting.hlsl` portieren. Belegung und beleuchtete
   Oberflächen einzeln prüfen. Zwischen Tiefenpass und opakem Materialpass
   zunächst mit `surface_cache_apply.hlsl` die direkte Abfrage des Cache als
   Diagnosebild prüfen. Für das Qualitätsprofil auf die Bildschirmproben
   aus `surface_cache_gather.hlsl` umschalten. Mit einer diffusen Reflexion
   und deaktivierter Historie beginnen. Die indirekte Bestrahlungsstärke
   separat anzeigen und in `pbr_gi.hlsl` genau einmal verrechnen.
3. **G3 Bewegung und Historie.** Nach dem Vorbild von `CollectDirtyBoxes`
   alte und neue Objektbereiche bei Bewegung oder Entfernung invalidieren.
   Beleuchtungsänderungen ebenfalls aktualisieren. Erst dann zeitliche
   Wiederverwendung aktivieren. Historie bei widersprüchlicher Tiefe oder
   Normale verwerfen und bei Kameraschnitt, Größenänderung, Projekt- oder
   Gerätewechsel löschen. Zahl der Bilder bis zur Stabilisierung protokollieren.
4. **G4 Radiance Cascades.** Über `addons/surface_cache/SurfaceCacheGather.hpp`
   den alternativen Gather aus `shaders/radiance_cascades.hlsl` einbinden.
   Jeweils genau einen Gather aktivieren. Beide Verfahren in derselben Szene
   bei gleichem Licht und dokumentiertem Speicherbudget vergleichen.

**Abnahme.** Aus `tests/test_gi.cpp` den dunklen Raum und die gleichmäßig
beleuchtete Umgebung als Browserfälle übernehmen. Eine farbige Seitenwand
muss auf die benachbarte weiße Fläche abfärben. Eine geschlossene Trennwand
darf kein Licht durchlassen. In „Room 2“ zusätzlich große einfarbige Wände,
Boden, Decke und bewegte Objekte prüfen. Licht ausschalten und Würfel entfernen.
Keine wandernden Flecken, Helligkeitssprünge oder zurückbleibenden Lichtabdrücke
akzeptieren. Bei fehlender Unterstützung GI deaktivieren und IBL ausweisen.

## K1 Zusammenspiel und Abnahme je Schritt

- **Reihenfolge.** Schatten und nötige Tiefeninformationen erzeugen, GI für
  die Materialauswertung bereitstellen, opake HDR-Szene mit SSR-Eingaben
  zeichnen, Reflexionen zusammensetzen und das Bild ausgeben. UI aus den
  Reflexionsdaten heraushalten. Die acht Ein-/Aus-Kombinationen von Schatten,
  SSR und GI prüfen. Größenänderung und Projektwechsel dürfen keine Ressourcen
  oder Historien aus dem vorigen Bild übernehmen.
- **Startbedingung.** Erst aufnehmen, wenn Shader, Texturen und Pipelines
  bereit sind. Im Editor `frame_stats.shadersCompiling` über mehrere Bilder
  prüfen, besonders beim DX11-Kaltstart. Im Browser fertige Pipelines,
  geladene Ressourcen und erfolgreiche erste Ausgabe bestätigen. Bei
  nachladenden Shadern die Messfolge verwerfen und wiederholen.
- **Vergleich.** Vor und nach jeder Änderung Vulkan und DX11 bei identischen
  Einstellungen aufnehmen. WebGPU beim gleichen Funktionsumfang gegen beide
  prüfen. Je mindestens 120 aufeinanderfolgende Bilder bei ruhender Kamera,
  langsamer Kamerafahrt, direkt nach dem Anhalten ohne Kameraschnitt und mit
  bewegten Objekten aufzeichnen. Revision, Adapter, Auflösung, Ausgabeformat,
  Farbraum, aktive Optionen, Bildnummern und Zeitstempel sichern.
- **Bildstabilität.** Bildfolgen in Bewegung anschauen. Helligkeitsverlauf und
  Differenzbilder für Wand, Boden, Schattenkante, Spiegelung und weitere
  Oberflächen getrennt auswerten. Bei Kamerafahrten dieselben Oberflächenpunkte
  verfolgen. Auffällige Bilder mit Passausgabe und reproduzierbarer Szene
  sichern. Sichtbares Flimmern, fleckige Beleuchtung oder instabile Reflexionen
  sperren die Freigabe unabhängig von der Bildrate.
- **Betrieb.** Ladezeit, Speicherbedarf, Median und 95. Perzentil der
  Framezeiten ohne Aufnahmeaufwand messen. Beim Export die enthaltenen
  Varianten und beim Start die aktive Auswahl samt Gründen für abgeschaltete
  Funktionen anzeigen. WebBounce und WebOrbit mit dem bisherigen Profil erneut
  prüfen. Vor einer Empfehlung für Mobilgeräte auf einem echten Telefon über
  HTTPS testen. Weitere Lichtquellen, Kantenglättung, Bloom und AO jeweils
  getrennt abnehmen.

### Offene Nachweise

Der erste [Desktop-Vergleich](WEBGPU_REGRESSION.md) zeigte zeitweise
fehlende Geometrie beim DX11-Kaltstart und ungleichmäßige Würfelschritte
unter Vulkan. Die Wiederholungen mit Shaderstatus und festen Bildnummern
stehen in [WebGallery unter Windows](WEBGPU_GALLERY_DESKTOP.md).
Die [Browser-Messungen](WEBGPU_GALLERY_BROWSER.md) dokumentieren die
implementierten Pässe, die Bildfolgen und die offenen Abnahmepunkte.
Das Qualitätsprofil ist eine Beta. Die GI-Verfahren bleiben für normale
Exporte deaktiviert. Der Telefontest steht aus.
