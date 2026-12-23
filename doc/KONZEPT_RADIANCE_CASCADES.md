# Konzept: Radiance Cascades für KROM

Stand: 2026-12-08, Phase 1 (Analyse). Branch `feature/radiance-cascades`. Ein Prototyp läuft als
Add-on `addons/radiance_cascades` auf Vulkan und DX11; dieses Papier bewertet ihn gegen die Quellen
und legt die nächsten Schritte fest.

Kennzeichnung: **[Q]** steht in einer Quelle, **[M]** in KROM gemessen, **[A]** eigene Annahme oder
Schätzung, noch nicht belegt.

## Kurzfassung

- **Verfahren:** World-Space Radiance Cascades mit der vorhandenen Software-BVH bleiben die Basis.
  Ziel ist die dünn besetzte Fassung (Sonden nur an Oberflächen) mit Entfernungsstufen.
  Split Radiance Cascades werden danach als Vergleich gebaut, nicht sofort.
- **Grund:** Screen-Space-Varianten verlieren Licht von außerhalb des Bildes oder flackern bei
  Kamerabewegung [Q2, Q3]. Split RC ist das modernste Verfahren, aber bewegte Objekte sind dort
  ausdrücklich offen [Q4], und genau da liegt unser verbleibender Fehler.
- **Reihenfolge:** 1. Kacheln in der Ferne, 2. hüpfender weicher Schatten, 3. Prüfszenen und
  Debug-Ansichten, 4. dünn besetzte Sonden, 5. Split RC im Vergleich. Jeder Schritt hat ein
  Messziel und einen Abbruchpunkt.

## Quellen: was gelesen wurde

| Nr. | Quelle | Gelesen | Verwendbar |
|---|---|---|---|
| Q1 | Sannikov, *Radiance Cascades* (2023) | LaTeX-Quelle: Kaskaden, 3D, Grenzen, Ausblick | ja |
| Q2 | Abou Dan, Jensen, *Screen Space Global Illumination Using RC in 3D Video Games* (Chalmers 2025, 310623) | **nur Zusammenfassung**, die Arbeit selbst ist nicht öffentlich abrufbar | nur Leistungswerte und Einschränkungen, **keine Implementierungsdetails** |
| Q3 | Gavras, *Exploration and Optimization of RC for Real-Time Applications* (Chalmers 2025, 310889) | Vergleich, Intervalle, Pre-Averaging, Ergebnisse, Fazit | ja |
| Q4 | Freeman, Sannikov, Pitt-Francis, *Split Radiance Cascades* (2026) | vollständiger Text ohne Abbildungen | ja |
| Q5 | `three-rc` (Bennett) | README und Parameter | **nur zum Verstehen: „All rights reserved“, kein Code übernehmen** |
| Q6 | radiance.wiki, radiance-cascades.com, jason.today/rc | 8 Seiten, überwiegend 2D | Begriffe und Artefakte |
| Q7 | Videos von Blackline Interactive | nicht ausgewertet | nein, kein Quellcode und keine prüfbaren Messwerte |

**Regeln für die Quellen** (Vorgabe des Nutzers, 2026-12-08): Technische Grundlage sind Q1, Q3 und Q4, dazu
Q5 zum Verstehen. Aus Q2 wird nichts abgeleitet, was nicht in der Zusammenfassung steht. Was keine Quelle
beschreibt, ist als eigene Entscheidung [A] oder eigene Messung [M] gekennzeichnet.

Fehlende Angaben: Q4 nennt im Text weder Auflösung noch Sondenabstand in Metern zu den Zeiten; die
Abbildungen von Q4 wurden nicht ausgewertet. Q1 lässt die Startwerte (Abstand, Richtungen, erste Länge)
ausdrücklich offen.

## Grundlagen

Nahe Verdeckung ändert sich räumlich schnell, braucht aber wenige Richtungen; bei fernem Licht ist
es umgekehrt (Penumbra-Bedingung [Q1]). Kaskade `i` deckt deshalb nur die Strecke `[t_i, t_(i+1)]` ab:

- Sondenabstand `D_i = D_0 * 2^i`
- Richtungen `N_i = N_0 * 4^i`
- Trifft ein Strahl in seinem Abschnitt nichts, liefert die nächste Kaskade das Licht ihrer vier
  Unterrichtungen (Merge): `L = R + T * L_(i+1)`, `T` ist 0 bei Treffer, sonst 1.

**Länge der Abschnitte.** Q1 leitet Faktor 2 her. Q4 begründet Faktor **4**: Der Winkelfehler
`L_i * sqrt(4*pi / N_i)` wächst dann wie der Sondenabstand, beide Fehler bleiben gleich groß. Laut Q4
verringert das die Artefakte deutlich (dort an einem 2D-Vergleich gezeigt). Q3 nutzt ebenfalls 4.

**Speicher.** Ein volles 3D-Gitter kostet insgesamt rund das Doppelte von Kaskade 0, aber schon
Kaskade 0 wächst mit der dritten Potenz der Szenengröße. Q1 nennt das für große Szenen ein
Ausschlusskriterium.

## Der Prototyp im Vergleich mit Q4

| | KROM-Prototyp | Split RC [Q4] |
|---|---|---|
| Sonden | volles Gitter 48 x 24 x 48, 4 Kaskaden | Hash-Tabelle, nur an sichtbaren Flächen |
| Abstand | 0,25 m | passend zur Bildgröße, Stufen nach Entfernung |
| Richtungen Kaskade 0 | 16 | 32 |
| Erster Abschnitt | 1,5 Sondenabstände | rund 1,6 Sondenabstände |
| Abschnittsfaktor | **2** | **4** |
| Strahlen | pro Sonde und Kaskade, 1,66 Mio. Abschnitte je Bild | ein voller Strahl je Pixel, auf die Kaskaden aufgeteilt |
| Reichweite | **12 x 6 x 12 m** | unbegrenzt über Stufen |
| Zeitliche Glättung | 0,1 s in den Sonden, abschaltbar | optional, 10 Bilder |
| Bewegte Objekte | unterstützt, weicher Schatten hüpft | „future work“ |
| Zeit | 2,9 ms, GTX 1660, 1244 x 722 [M] | 8,6 bis 11,5 ms, RTX 3080 Laptop mit OptiX; Auflösung im Text nicht genannt |

Die Zeiten sind **nicht direkt vergleichbar** (andere Szenen, Karte, Strahlverfolgung).

### Stand der Messungen in Room 2 [M]

| Prüfung | bisherige GI | Cascades |
|---|---|---|
| Flackern durch GI, langsames Drehen vor der Wand | 100 % | rund 13 % |
| dasselbe, schnelles Drehen | 100 % | rund ein Drittel |
| GPU-Zeit im überdachten Raum, Vulkan | 3,4 ms | 2,9 ms |

Teilzeiten: Links 0,61, Kaskade 3 bis 0: 0,18 / 0,24 / 0,38 / 0,74, Integration 0,25, Ausgabe 0,21 ms.
GPU-Speicher des Add-ons, aus den Puffergrößen berechnet: rund 24 MB, davon 16 MB Verlauf für zwei Ansichten.

### Bekannte Fehler und ihre Ursachen

1. **Kacheln auf fernen Flächen.** Außerhalb des Sondenbereichs liest der Pixel die 0,5-m-Zellen des
   Surface Cache direkt und ungeglättet. Vom Nutzer als größter Mangel benannt.
2. **Weicher Schatten eines bewegten Objekts hüpft, seine Rückseite wird heller und dunkler.**
   - Der Sprung steckt im Licht der Cascades: bis 20 % je 2-cm-Schritt in der Irradiance. Die Dämpfung
     der Spiegelung schwankt nur um 2,6 %, die Normalmap ist also nicht die Ursache [M].
   - Viermal so viele Strahlen halbieren die häufigen Sprünge am Boden, nicht die größten, und kosten
     6,2 statt 2,4 ms [M].
   - Vermutung [A]: Das Objekt fährt durch ein festes Gitter; Sonden geraten in das Objekt oder werden
     verdeckt, und ihr Anteil schaltet hart um.
3. **Grobe Flecken.** Vermutlich 16 Richtungen und Abschnittsfaktor 2 [A], siehe Schritt 2.

Behoben sind das Lichtleck an Raumkanten (Gitter lag genau auf den Kanten) und das Wandflimmern.

## Bewertung der Varianten

Aufwand und Bildqualität ohne Kennzeichen sind Einschätzungen [A].

| Variante | GPU | Speicher | Aufwand | Qualität und Off-Screen | Kamerabewegung | DX11 / SM 5.0 |
|---|---|---|---|---|---|---|
| 1 Screen-Space RC | gering, 2 bis 26 ms je Stufe [Q2] | 0,03 bis 3,9 GiB [Q2] | mittel | **kein Licht und keine Verdeckung von außerhalb des Bildes** [Q2] | ändert sich mit dem Bildausschnitt | ja |
| 2 Screen-Sonden, World-Space-Intervalle | hoch: 33 bis 156 ms, M1, 1080p [Q3]; 30 bis 50 ms, RTX 3060 [Q1] | bildabhängig | mittel | Off-Screen ja | **flackert** [Q3] | ja |
| 3 World-Space, volles Gitter (Prototyp) | 2,9 ms [M] | wächst kubisch | vorhanden | Off-Screen ja, Reichweite begrenzt | ruhig [M] | läuft |
| 4 Dünn besetzt, World-Space | je Stufe geringer als 3 [A] | wächst mit der Oberfläche | mittel bis hoch | wie 3, ohne Reichweitengrenze; Sonden in Wänden verdunkeln [Q4] | ruhig, weil in der Welt fest | ja, mit 32-Bit-Schlüsseln |
| 5 Split RC | offen auf GTX 1660 | wie 4 | hoch | löst Sonden in Wänden [Q4], **bewegte Objekte offen** | ruhig [Q4], Rauschen ohne Glättung möglich | ja, Umbau nötig: keine 64-Bit-Atomics, keine Wave-Befehle |
| 6 Software-BVH | Strahlquelle für 2 bis 5 | vorhanden | vorhanden | exakt auch bei dünnen Wänden | neutral | läuft |
| 7 Signed Distance Fields | Strahlen eventuell billiger | zusätzliche Distanzfelder | hoch: Erzeugung je Mesh | dünne Wände und bewegte/geskinnte Meshes problematisch | neutral | ja |

6 und 7 sind keine eigenen Kaskadenverfahren, sondern liefern die Strahlen.

**Entscheidung: 4 auf Basis von 6**, erreicht über einen Zwischenschritt mit Entfernungsstufen im vollen
Gitter. Die Stufenlogik (Auswahl, Überblendung) wird für Variante 4 weiterverwendet. Variante 5 nutzt
dieselbe Hash-Tabelle und denselben Merge und lässt sich danach mit begrenztem Aufwand vergleichen.

## Einbindung in die Engine

Bleibt wie im Prototyp, ohne Änderung am Core:

- Add-on `engine_radiance_cascades` hängt über `ISurfaceCacheGather` am Surface Cache und schreibt die
  vorhandene GI-Textur (`TexSlots::GlobalIllumination`). Der RenderGraph-Pass `RadianceCascades` liest
  die Tiefe und läuft vor Opaque.
- Vom Surface Cache kommen BVH, Materialwerte, Emission und das Licht am Treffpunkt. Emissive
  Materialien, dynamische Lichter und mehrfache Reflexion sind damit angeschlossen.
- Es gibt keinen G-Buffer; die Normale stammt aus der Tiefe. Feine Normalen bleiben Sache des PBR-Shaders.
- Vulkan kann in KROM keine UAV-Texturen beschreiben: alle Daten in strukturierten Puffern.
- SM 5.0: höchstens 8 UAVs, nur 32-Bit-Atomics. Summen als Festkommazahl wie im Surface Cache.

## Schritte

Jeder Schritt endet mit Messung, GI-Tests, Lauf auf DX11 und Vulkan und einer Sichtprüfung durch den Nutzer.

### Schritt 1: Entfernungsstufen gegen die Kacheln

Vier ineinanderliegende Volumen mit 0,25 / 0,5 / 1 / 2 m Abstand, also 12 / 24 / 48 / 96 m Kantenlänge.
Überblendung am Rand jeder Stufe, wie die Stufen in Q4. Stufe 0 rechnet jedes Bild, die äußeren
abwechselnd in Teilen.

- Kosten [A]: alle Stufen jedes Bild wären rund 10 ms, zu viel. Mit verteilten äußeren Stufen Ziel
  höchstens 1,5 ms zusätzlich. Speicher rund 80 bis 100 MB, aus den heutigen Puffergrößen berechnet.
- **Ziel:** keine sichtbaren Zellkanten in Room 2, `car` und Room 0; zusammen höchstens 4,5 ms auf der
  GTX 1660 bei 1244 x 722.
- **Abbruch:** über 6 ms oder sichtbare Stufenwechsel beim Gehen, die sich nicht überblenden lassen.
  Dann direkt Schritt 4.

**Ergebnis (2026-12-08) [M], Sichtprüfung durch den Nutzer offen.** Gebaut sind vier Stufen. Aus Q4 stammt nur
die Idee der Stufen nach Entfernung mit Überblendung; alles Folgende sind eigene Entscheidungen [A]:

- Stufe 0 rechnet jedes Bild, die äußeren nacheinander in je vier Teilen. Jede äußere Stufe wird alle 12 Bilder
  neu und ist über 0,3 s geglättet.
- Die Überblendung hängt waagerecht am Abstand zur Kamera (von 14 bis 18 Sondenabständen). Am Rand des Volumens
  sprang sie mit, weil das Volumen in Schritten von 8 Abständen folgt. Reichweite der Stufen: 4,5 / 9 / 18 / 36 m.
- Die äußeren Stufen verfolgen je Richtung 3 x 3 (Kaskade 3) oder 2 x 2 Strahlen (Kaskade 2 und 1). Mit einem
  Strahl leuchtete bei 0,5 m Abstand das dunkle Ende des überdachten Raums (mittlere Abweichung zur bisherigen GI
  13,9 von 255, mit 2 x 2 Strahlen 3,6, mit 4 x 4 in Kaskade 3 1,2; 3 x 3 wurde dort nicht einzeln gemessen).

| Prüfung | Ergebnis |
|---|---|
| Zellkanten Room 2 (Vulkan, DX11) und Room 0 (Vulkan) | in den geprüften Ansichten keine mehr |
| Zellkanten `car` | innerhalb 36 m ersetzt; dahinter schwach sichtbar (Szenenkamera steht weiter weg) |
| GPU-Zeit Vulkan, 1244 x 722 | `car` 2,3, Room 2 3,6 bis 4,5, **Room 0 5,1 ms** (Ziel 4,5 verfehlt, Abbruch 6 nicht erreicht) |
| Drehen vor der Wand, Flackern durch GI | langsam rund 30 %, schnell rund 50 % der bisherigen GI; mit vier Stufen nicht schlechter als mit einer |
| Gehen auf die Rückwand zu (0,05 m je Bild) | größter Schritt je Bild 1,6 von 255, kein Sprung. Die erste Messung (1,2) war ungültig, die Kamera stand dabei still; dies ist die Wiederholung |
| DX11 | läuft ohne Fehler im Log |

Offen:

- **Grobe Stufen sind neben einer Lampe dicht an der Wand zu dunkel.** Die Rückwand in Room 2 hat aus der Ferne
  Helligkeit 8 statt 29 und blendet zwischen 9 und 6 m Entfernung auf. Vermutung [A]: Die Sonden stehen bis zu
  1 m vor der Wand und sehen die helle Stelle von hinten, gemessen an der Wandnormalen.
- Die Ausgabe ist der teuerste neue Teil (bis 1,8 ms), weil im Übergang zwei Stufen gelesen werden.
- Speicher, aus den Puffergrößen berechnet: rund 50 MB für eine Ansicht, rund 95 MB für zwei.
- Die früher gemessenen 13 % beim langsamen Drehen ließen sich heute auch mit einer Stufe nicht wiederholen.

### Schritt 2: hüpfender weicher Schatten und Flecken

**Vorab behoben (2026-12-08): die hintere Fläche eines fahrenden Würfels blinkte.** Vom Nutzer beobachtet, in beiden
Fahrtrichtungen. Ursache [M]: Sonden, die im Würfel steckten, behielten durch die 0,1-s-Glättung das Licht aus seinem
Inneren, wenn er sie freigab. Jetzt erkennt ein Strahl pro Sonde, ob sie in einem Objekt liegt (erste Fläche von
hinten getroffen), und eine frei gewordene Sonde beginnt ohne Verlauf [A]. Voraussetzung: geschlossene Objekte mit
richtiger Wicklung.

| Größter Sprung zwischen zwei Bildern, nur indirektes Licht, 0 bis 255 (Vulkan) | vorher | nachher | bisherige GI |
|---|---|---|---|
| Würfel fährt zum Licht, abgewandte Fläche | 24 bis 43 | 4 bis 10 | 1,5 |
| Würfel fährt weg, zugewandte Fläche | 25 bis 32 | 3 bis 4,5 | 1,5 |

DX11 nach der Änderung: höchstens 3,7 und 1,1, über eine kürzere Strecke gemessen. Der Würfel wurde über MCP in
Schritten von rund 0,1 m bewegt, nicht im Play. Der Rest sind Stufen beim Wechsel der Sondenreihe. GPU-Zeit im
überdachten Raum 4,5 ms, praktisch unverändert.

**Der Nutzer sah danach im Play weiter ein Blinken.** Bei gleichmäßiger Bewegung je Bild (neu: `entityStep` im
MCP-Werkzeug `screenshot`) zeigten sich zwei weitere Ursachen [M], beide eigene Lösungen [A]:

1. **Licht von der falschen Seite.** Eine Sonde hinter dem Würfel übernahm das ferne Licht von einer gröberen Sonde
   davor, deren Strahl die beleuchtete Vorderseite traf. Jeder Strahl speichert jetzt, wie weit sein Treffer weg ist
   (6 Bit, Farbe dafür mit 7 statt 9 Bit). Treffer, die vor dem Ende des schon freien Wegs liegen, zählen nicht;
   bleibt keine Sonde übrig, läuft der Strahl selbst weiter. Die dunklen Würfelseiten leuchten nicht mehr grün.
2. **Wechselnde Sondenreihen.** Mit Suchabstand 0,25 lag eine Reihe mal vor, mal hinter der Fläche. Mit 1 liegen immer
   alle acht davor. Neuer Standard 1.

Licht vom Boden (Frage des Nutzers): rund ein Drittel des indirekten Lichts der hinteren Fläche nahe der Tür. Es ist
nicht die Ursache; ohne Bodenlicht blieb das Pulsieren.

| Pulsieren der hinteren Fläche (Spitze zu Spitze, 0 bis 255, nur indirektes Licht, DX11) | vorher | nachher | bisherige GI |
|---|---|---|---|
| zum Licht, x = 0,3 (Tür) | 11,4 | 7,4 | 4,7 |
| zum Licht, x = 1,2 | 9,0 | 0,8 | 2,1 |
| zum Licht, x = 2,1 | 7,8 | 4,3 | 1,7 |
| zum Licht, x = 5,7 | 18,7 | 4,3 | 2,5 |
| vom Licht weg, x = 3,3 | 4,6 | 2,5 | 3,0 |
| vom Licht weg, x = 2,4 | 4,7 | 3,6 | 2,9 |

**Vom Nutzer im Play bestätigt (2026-12-08): Der Würfel blinkt nicht mehr.**

**Kosten (Vulkan):** Room 2 jetzt 4,6 bis 5,9 ms. `car` 3,0 und **Room 0 6,3 ms**. Damit ist in Room 0 die
Abbruchgrenze von Schritt 1 (6 ms) überschritten. Schwache
Sonden wegzulassen sparte bis 0,4 ms, ergab aber Streifen auf den Wänden und wurde verworfen.

**Ausgabe in halber Auflösung (2026-12-08) [M].** Ein Pixel je 2 x 2 sucht seine Sonden, ein eigener
Durchgang (`RC_UPSAMPLE`) rechnet entlang der Flächen auf volle Auflösung hoch. Die Materialshader bleiben
unverändert. Vulkan, 1244 x 722, Summe beider Durchgänge:

| Ansicht | vorher | jetzt | bisherige GI (`SurfaceCacheApply`) |
|---|---|---|---|
| Room 2, sieben Ansichten | 4,5 bis 5,8 ms | 3,9 bis 4,95 ms | 3,4 ms (überdachter Raum, ältere Messung) |
| Room 0 | 6,3 ms | **5,4 ms** | 2,9 ms |
| `car` | 3,0 ms | 3,0 ms | 3,1 ms |

Die Abbruchgrenze (6 ms) ist wieder eingehalten, das Ziel (4,5 ms) in Room 0 und im langen Raum von Room 2 nicht.
Pulsieren am Würfel (Vulkan und DX11) und Ruhe beim Drehen sind unverändert. Unterschied im fertigen Bild:
nur an Kanten; in der reinen Lichtansicht einzelne dunkle Punkte an einer Deckenkante.

- Randpixel selbst nach Sonden suchen zu lassen kostete bis 1 ms, obwohl es wenige sind: Sie liegen in den
  Ecken, wo die meisten Sichtstrahlen nötig sind. Jetzt ein weiches Mittel der 4 x 4 Nachbarn.

**Kurze Strahlen vom Pixel (2026-12-08).** Der Nutzer sah den weichen Schatten neben dem fahrenden Würfel flackern
und beim Entfernen verschwinden, in `car` helle Kacheln um eine ferne Leuchte. Der Schatten stand nur in den Sonden:
Er sprang von Sonde zu Sonde und fehlte, sobald eine gröbere Stufe übernahm. Das ist nicht mehr reines RC:

- Jeder Pixel der halben Auflösung verfolgt 4 Strahlen bis 2 m von der eigenen Fläche aus. Trifft einer nichts, liest
  er das Licht der Sonden am Strahlende. Vorbild ist der Übergang von den Screen Probes zum World Radiance Cache in
  Lumen; Anzahl, Länge und Filter sind eigene Wahl [A].
- 8 x 8 Pixel teilen sich 256 feste Richtungen, ein Filter entlang der Fläche mittelt sie. Jede Zeile und Spalte des
  Musters deckt die Halbkugel für sich ab; mit einer einfacheren Reihenfolge wurden Kanten zackig [M].
- Das gefilterte Licht wird über 0,1 s mit den letzten Bildern gemischt. Damit gibt es neben der Glättung der Sonden
  auch einen Verlauf im Bild.
- Sondenabstand 0,5 statt 0,25 m, die Stufen reichen 9 / 18 / 36 / 72 m weit. Dahinter wird zwischen den Zellen des
  Surface Cache interpoliert statt nur eine gelesen.
- Die feinste Stufe und die äußeren rechnen im Wechsel. Die feinste ist jedes zweite Bild neu, jede äußere alle 24.

| Room 2 [M] | vorher | jetzt | bisherige GI |
|---|---|---|---|
| Schatten / freier Boden bei 2,2 / 3,5 / 5 / 7 m | 0,55 / 0,51 / 1,01 / 0,99 | 0,30 / 0,29 / 0,32 / 0,36 | 0,49 / 0,51 / 0,53 / 0,64 |
| größter Sprung je Bild neben dem fahrenden Würfel (x = 3,2) | 4,0 | 0,9 bis 1,0 | 0,6 bis 1,1 |
| dasselbe an der Tür (x = 1,4) | nicht gemessen | 8 bis 9 | 3,8 bis 3,9 |

Der Schatten ist dunkler als in einer Vergleichsrechnung mit 12 m langen Strahlen (0,47 bis 0,55).

| Vulkan, 1244 x 722, Summe aller Durchgänge [M] | zuvor | jetzt | bisherige GI |
|---|---|---|---|
| Room 2 (Testansicht am Würfel) | 4,5 ms | 3,8 ms | nicht gemessen |
| Room 0 | 5,4 ms | **5,5 ms** | 2,9 ms |
| `car` (Ansicht mit der Leuchte) | nicht gemessen | 4,2 ms | 3,6 ms |

Die Zeiten sind Mittel über die abwechselnden Bilder; einzelne Bilder liegen darüber. Das Pulsieren der hinteren
Würfelfläche liegt bei 0,7 bis 5,1. Offen: die Tür, ein Fleck links neben der Leuchte in `car`, Lichtlecks an dünnen
Wänden (nicht eigens geprüft).

**Wand wird beim Näherkommen heller, Punkte an der Laterne, Streifen am Würfel (2026-12-08).** Drei Beobachtungen des
Nutzers, drei Ursachen:

1. **Wand (Room 2).** Das Licht ist echt (Sonnenfleck und Punktlicht), fehlte aber aus der Ferne: In den äußeren Stufen
   ging es bei der Übergabe zwischen Sonden verloren, die 2 m und mehr auseinanderliegen. Nur die feinste Stufe hat
   noch alle vier Kaskaden. Die äußeren haben zwei: Kaskade 0 verfolgt ihre Strahlen 8 Sondenabstände weit selbst
   (4 je Richtung, je Sonde anders gedreht), dann übernimmt Kaskade 2 [A].
   - Ganz ohne Übergabe blieben in `car` rote Flecken einer kleinen Leuchte; bei 4 Sondenabständen brach die Wand
     wieder ein [M].
   - Benachbarte Sonden der äußeren Stufen, die sich sehen, werden gemittelt. Vorbild ist der Filter des World Radiance
     Cache in Lumen (`FilterProbeRadianceWithGatherCS`, UE 5.3); dort zählt der Winkel der Treffer, hier die Sicht [A].
2. **Punkte (Room 0).** Einzelne Pixelstrahlen trafen die sehr hellen Stellen dicht an der Lampe. Das direkte Licht am
   Treffer wird jetzt über die Breite des Strahls gemittelt (9 Stellen) und bei Pixelstrahlen begrenzt. Die Grenze ist
   eigene Wahl [A] und nimmt direkt an der Lampe etwas Licht weg.
3. **Streifen am Würfel (Room 2).** Der neue Bildverlauf kannte die Bewegung von Objekten nicht und zog altes Licht über
   die Flächen. Er rechnet sie jetzt ein.

| Helligkeit eines Wandpunkts in Room 2, nur indirektes Licht, 0 bis 255 (Vulkan) [M] | nah | | | fern |
|---|---|---|---|---|
| vorher (5 / 8 / 12 / 16 m) | 96 | 90 | 34 | 31 |
| jetzt (5 / 9 / 13 / 16 m) | 92 | 90 | 85 | 76 |
| bisherige GI (5 / 9 / 13 / 16 m) | 94 | 100 | 104 | 94 |

Ein zweiter Punkt weiter oben an der Wand ist deutlich dunkler als in der bisherigen GI (49 bis 81 statt 111 bis 118).

| GPU-Zeit, 1244 x 722 [M] | `RadianceCascades` | mit Filter und Hochrechnen (rund 0,55 ms) | bisherige GI |
|---|---|---|---|
| Room 2 | 3,8 bis 4,1 ms | 4,3 bis 4,7 ms | 3,5 ms |
| `car` | 3,8 ms | 4,4 ms | 3,4 ms |
| Room 0 an der Laterne | 6,2 ms | **6,8 ms** | 3,8 ms |

Room 0 liegt an der Laterne damit über der Abbruchgrenze von 6 ms; 4,1 ms davon sind die Pixelstrahlen.
Offen: ein sichtbarer Rand um das Lampenlicht an der Rückwand von Room 2 aus 5 m, schwache Flecken in der Ferne,
schwache Streifen an der Wand neben dem fahrenden Würfel, die Sprünge an der Tür (9 bis 10,6, bisherige GI rund 5).

**Gemeinsame Ursache der Flecken und Sprünge (2026-12-08, Umbau versucht und zurückgenommen).** Auf Wunsch des Nutzers
allgemein statt Stelle für Stelle: Licht aus der Ferne wird mit zu wenigen Richtungen gespeichert und gelesen.

Nach [Q4] hat jede Sonde zwei Fehler: den Abstand der Richtungen am Ziel, `r * sqrt(4*pi / N)`, und den Abstand der Sonden.
Die Zahl der Richtungen `N` muss deshalb mit der Entfernung `r` wachsen. Die Pixelstrahlen verletzen das: 256 feste
Richtungen bis 2 m, danach lesen sie Kaskade 0 mit nur 16. Jede davon ist rund 50 Grad breit. Auf 8 m Entfernung sind das
7 m, mit 256 Richtungen 1,8 m. Ein kleiner heller Bereich wird so über eine viel zu breite Richtung verteilt.

Geprüft in Room 2, Blick auf die weiße Wand, vier Würfelstellungen, nur indirektes Licht (0 bis 255), Abweichung von einer
Vergleichsrechnung mit 64 langen Strahlen je Texel [M]:

| Versuch | Abweichung |
|---|---|
| heutiger Stand | 27 bis 30 |
| viermal so viele Pixelstrahlen | 27 |
| Sonden ohne Übergabe, 64 Strahlen je Richtung | 48 |
| Strahl nach 2 m in 16 Richtungen gerundet | 44 |
| in 64 Richtungen | 15 |
| in 256 Richtungen | 4,3 |
| Richtung genau, aber ab der nächsten Sonde (0,5 m) | 4,8 |
| wie Kaskade 2: 256 Richtungen, Sonden alle 2 m, verdeckte Sonden durch den Strahl selbst ersetzt | 4,9 (zu günstig) |
| dasselbe nur mit sichtbaren Sonden, Abstand 2 m / 1 m / 0,5 m | **7,7** / 6,4 / 5,5 |
| bisherige GI | 11,7 |

Mehr Strahlen helfen also nicht, feinere Richtungen schon. Der Sondenabstand zählt in dieser Nahansicht weniger. Nicht belegt ist, dass
damit auch die Sprünge bei Bewegung verschwinden: Die Versuche mit gerundeter Richtung nutzten Zufallszahlen und
rauschten selbst. Die Vergleichsrechnung liest das zweite Zurückwerfen und alles hinter 12 m ebenfalls aus den Sonden. Eine Szene, eine Ansicht.

**Vorschlag:** Die Pixelstrahlen gehen nach 2 m mit Kaskade 2 weiter statt mit Kaskade 0. Das ist die Regel von RC selbst,
und in der feinsten Stufe wird Kaskade 2 schon berechnet. Sie braucht dafür Glättung und Ablage für alle Stufen.

- **Ziel:** Abweichung unter 12 (bisherige GI) in Room 2, Unruhe an der Tür höchstens halb so groß wie heute, Room 0 unter 6 ms.
- **Abbruch:** Bleibt die Abweichung über 20 oder wird es teurer als heute, wird der Umbau zurückgenommen.

**Ergebnis: zurückgenommen.** Gebaut war Kaskade 2 mit eigener Glättung in allen Stufen; jeder Pixelstrahl las nach 2 m die
fernen Sonden, die eine Nachbarsonde der Kaskade 0 sieht. Kaskade 3 entfiel. Vulkan, beide Stände mit denselben Skripten [M]:

| | vorher | Umbau | bisherige GI | Ziel |
|---|---|---|---|---|
| Abweichung Room 2, Nahansicht | 29 | 13,2 | 10,6 bis 12,3 | unter 12, verfehlt |
| Unruhe an der Tür | 1,33 bis 1,36 | 0,57 bis 0,74 | 0,35 bis 0,50 | höchstens die Hälfte, knapp |
| Room 2, ms ohne Filter und Hochrechnen | 3,8 | 4,2 bis 4,5 | | nicht teurer, verfehlt |
| Room 0 an der Laterne, ms | 6,4 | 7,4 | 3,8 | unter 6, verfehlt |
| car, ms | 3,8 | 5,2 | 3,4 bis 3,6 | nicht teurer, verfehlt |
| Wand in Room 2 aus 5 / 9 / 13 / 16 m, Helligkeit an einer Stelle | 109 / 128 / 105 / 96 | 111 / 89 / 34 / 42 | 120 / 123 / 123 / 114 | |

Die Nahansicht wurde deutlich besser, der helle Fleck an der Wand verschwand. Aus der Ferne wurde die Rückwand aber viel zu
dunkel, und Wände und Boden wurden fleckig. Vermutung, nicht geprüft [A]: In den äußeren Stufen stehen die Sonden der Kaskade 2
4 m und weiter auseinander, in einem Raum sieht die Fläche davon kaum eine. Feinere Richtungen allein reichen also nicht; mit
festem Gitter bräuchte es zugleich dichtere Sonden, und das kostet noch mehr. Strahlen, die an der Fläche starten (Schritt 5),
umgehen das.

Weitere gelesene Arbeiten (Volltext, in den genannten Teilen):

| Arbeit | Was sie zum Problem sagt |
|---|---|
| Majercik u. a., *Scaling Probe-Based Real-Time Dynamic GI* (arXiv 2009.10796) | kleine helle Quellen lassen Sonden aufblitzen; Glättung je nach Größe der Änderung, bewusst auf Kosten der Reaktion |
| Boissé u. a., *GI-1.0* (arXiv 2310.19855) | Strahlen dorthin lenken, wo Licht erwartet wird; am Treffer vorgefiltertes Licht |
| Cosin Ayerbe u. a., *Dynamic Voxel-Based GI* (CGF 2025) | feste Szene einmal mit 128 Strahlen je Voxelseite, dieselben Richtungen danach nur gegen bewegte Objekte; die Autoren melden ein ruhigeres Bild als mit Lumen |
| Crassin u. a., *Voxel Cone Tracing* (2011) | vorgefilterte Kegel statt Strahlen, rauschfrei; weite Kegel überschätzen ferne Verdeckung |

Die Trennung in feste Szene und bewegte Objekte ist der zweite Kandidat, gegen Sprünge bei Bewegung.

Ursprünglich geplant, nicht ausgeführt: drei getrennte Versuche, jeweils gegen den heutigen Stand:

1. Abschnittsfaktor 4 statt 2 [Q4].
2. 32 statt 16 Richtungen in Kaskade 0 [Q4].
3. Sonden in oder dicht an Objekten weich statt hart ausblenden [A].

- **Ziel:** größter Sprung der Irradiance je 2-cm-Schritt von 20 % auf höchstens 5 %, Ruhe beim Drehen
  nicht schlechter als heute.
- **Abbruch:** schafft keine Kombination die Hälfte, wird nicht weiter abgestimmt. Dann entscheidet
  der Vergleich in Schritt 5, dessen Strahlen an der Oberfläche statt an der Sonde starten.

### Schritt 3: Prüfszenen und Debug-Ansichten

- Cornell Box, Raum mit fahrendem Objekt und bewegter Lampe, Raum nur mit emissiver Fläche, geschlossener
  dunkler Raum; alle im Editor nachbaubar.
- Referenz: dieselbe Ansicht mit sehr vielen Strahlen über die vorhandene BVH, damit Fehler eine Zahl haben.
- Ansichten: Sonden, einzelne Kaskade, Richtungen, Abschnitte, Sichtverbindungen, Ergebnis des Merge,
  Irradiance, Stufe. Dazu GPU-Zeit je Teil (vorhanden) und Speicher.

### Schritt 4: dünn besetzte Sonden

Sonden nur neben sichtbaren und vom Cache getroffenen Flächen, 32-Bit-Schlüssel, Stufen aus Schritt 1.

- Vorab zählen, wie viele Sonden des Gitters überhaupt neben Flächen liegen. **Nur bauen, wenn es in den
  Prüfszenen weniger als die Hälfte ist**, sonst lohnt die Hash-Tabelle nicht.
- **Ziel:** gleiches Bild wie Schritt 1 bei weniger Zeit und Speicher.

### Schritt 5: Split RC im Vergleich

Ein Strahl je 2 x 2 Pixel von der sichtbaren Fläche, aufgeteilt auf die Kaskaden [Q4].

- **Ziel:** weniger Fehler gegen die Referenz und kleinere Sprünge am bewegten Objekt, bei höchstens 5 ms.
- **Abbruch:** ohne zeitliche Glättung sichtbares Rauschen oder über 7 ms.

**Vorversuch (2026-12-08): Ziele erreicht, Sichtprüfung durch den Nutzer offen.** `shaders/radiance_cascades_split.hlsl`,
nur mit der Umgebungsvariable `KROM_RC_SPLIT` und nur Vulkan; ohne sie bleibt alles wie bisher.

Nach [Q4]: Sonden nur an sichtbaren Flächen, vier Kaskaden, Richtungen und Länge je Faktor 4, Strahlenfolge R2 in
zusammenhängenden Abschnitten je Sonde, Stufen nach Entfernung mit Überblendung, Mischen nur vorhandener Sonden.
Abweichend, eigene Wahl [A]: 128 statt 32 Richtungen in Kaskade 0, ein Strahl je 2 x 2 Pixel, eine ringförmig belegte Tabelle
mit 32-Bit-Schlüsseln statt der 64-Bit-Hashtabelle, zweites Zurückwerfen aus dem Surface Cache, Sonden über 0,1 s geglättet,
danach die vorhandenen Filter. Sondenabstand 0,25 m.

Neue Referenz: 64 lange Strahlen je Texel, ganz ohne Sonden. Die alte las das zweite Zurückwerfen aus den Sonden und war
zu dunkel; Werte gegen die alte und die neue Referenz sind nicht vergleichbar. [M]:

| Vulkan, 1244 x 722 | RC bisher | Split | bisherige GI |
|---|---|---|---|
| Room 2 nah, Abweichung (32 Richtungen: 15) | 20,9 | 8,2 | 4,7 |
| Room 2 nah, Unruhe an der Tür bei fahrendem Würfel | 1,36 | 0,35 | 0,30 bis 0,50 |
| Wand beim Drehen, Unruhe | 0,29 bis 0,36 | 0,27 | 0,20 |
| Room 2 aus 5 / 13 / 16 m, Abweichung | | 8,5 / 6,2 / 6,2 | 15,3 / 9,2 / 10,4 |
| Room 2 aus 9 m, Abweichung | | 14 bis 24 | 13 |
| Room 0 an der Laterne / weiter weg, Abweichung | | 11 bis 21 / 4,2 | 10,6 / 7,9 |
| car, zwei Ansichten, Abweichung | | 5,9 / 11,0 | 94 / 94 |
| ms ohne Filter und Hochrechnen (etwa 0,5): Room 2 / Room 0 / car | 3,8 / 6,4 / 3,8 | 1,7 bis 2,5 / 2,7 bis 2,9 / 2,5 bis 2,7 | 3,5 / 3,3 bis 3,8 / 3,3 |

Nach einem Kamerasprung ist das Bild vom ersten Bild an fast sauber. Zwei Läufe der Referenz weichen in den beiden Ansichten mit
Spanne selbst um 8 bis 9 voneinander ab (das Licht des Surface Cache schwingt noch ein). Die fast schwarze bisherige GI in car ist
nicht untersucht; Referenz und Split behandeln Himmel und Strahlen ins Freie gleich, ein gemeinsamer Fehler wäre hier nicht sichtbar.

Offen: DX11, zwei Ansichten zugleich (Szene und Spiel teilen sich die Puffer), volle Tabellen bei sehr vielen Sonden,
Flächen nahe der Lampe etwas zu hell, Speicher (rund 170 MB), Spielmodus mit bewegten Figuren.

**Einbau (2026-12-09):** Split RC ersetzt das alte Sondengitter ganz; `shaders/radiance_cascades.hlsl` enthält nur noch
Split RC und die Filter, der Schalter „GI: Radiance Cascades“ startet es (keine Umgebungsvariable mehr). Einstellungen nur
noch Sondenabstand (Standard 0,25 m) und Glättung. Jede Ansicht (Szene, Spiel, Kameravorschau) hat eigene Sonden-Summen
über die letzten Bilder; die Puffer, die in einem Bild entstehen und vergehen, teilen sich die Ansichten. Summen je Richtung in
2 statt 3 Wörtern (Licht als RGB9E5-Mittel, Anteil und Zahl der Strahlen als Halbe). Speicher 133 MB mit einer Ansicht,
193 MB mit zwei (vorher rund 175 MB für eine). Wo der Vorrat an Sonden voll ist, liest ein Pixel die Zellen des Surface Cache
statt Schwarz; in Room 2, Room 0 (auch von oben über die ganze Halle) und car wurde der Vorrat nie voll [M].
DX11 läuft (Bild wie Vulkan). GPU-Zeit mit Filtern: Room 2 2,4, Room 0 3,0, car 3,4 ms (Vulkan) [M].
Seit 2026-12-09 ist RC der Standard, sobald die GI an ist (Nutzerurteil: deutlich besseres Bild); die Screen Probes bleiben per Schalter erreichbar. Seit 2026-12-09 auch Teil des exportierten Spiels: gespeichert als `giGather` (und `giCascadeSpacing`) im `rendering`-Block von krom-project.json, nicht mehr in editor.settings (doc/PLAN_GI.md, „GI im exportierten Spiel“).

Sichtprüfung des Nutzers (2026-12-09): Flächen an der Lampe nicht zu hell, fahrender Würfel ohne Schlieren und ohne Probleme. Offen bleibt nur Play mit bewegten Figuren.

**Schneller bei gleichem Bild (2026-12-22):**
- Gezielter Strahl zur Lampe: `TraceReaches` (`shaders/scene_bvh_trace.hlsl`, Gegenstück `WideBvhTraceReaches`) fragt nur, ob
  die Lampe der erste Treffer ist. Hinter ihrer Box wird nicht gesucht, ein Treffer davor beendet die Suche. Testszene mit
  40 000 Strahlen: keine Abweichung zum nächsten Treffer, 8,8 statt 13,4 Knoten und 3,7 statt 5,6 Dreiecke je Strahl [M].
  Hilft nur in Szenen mit leuchtenden Objekten.
- `RC_ARGS` schreibt die Gruppenzahlen der vorhandenen Sonden; Leeren, Einsammeln, Merge, Reduce, Emissive und Irradiance laufen
  über `ICommandList::DispatchIndirect` statt über den ganzen Vorrat. Ohne `SupportsDispatchIndirect()` wie bisher.
- GPU-Zeiten (vorher/nachher) und DX11 sind noch nicht gemessen bzw. geprüft.

**Schneller Modus (`giFast`, 2026-12-22), ab Werk aus:**
- Bei Bewegung verteilt sich eine Aktualisierung auf zwei Frames (`NextPhase`): erst Strahlen, dann Accumulate und Merge. Dreht sich
  die Kamera seit den letzten Strahlen um mehr als 8 Grad oder bewegt sie sich weiter als 2,8 Sondenabstände, rechnet der Frame alles.
- Höchstens rund 512 Strahlen je Sonde der Stufe 0 (`kFastRayCap`), gleichmäßig über das Bild gestreut und je Frame wechselnd.
- Surface Cache mit halbem Strahlbudget (`SurfaceCacheSettings::FrameRays`).
- Preis: Licht folgt Änderungen etwa halb so schnell, frisch sichtbare Flächen beginnen mit gröberem Licht.
- Nicht gemessen: GPU-Zeiten, Flackern und Bildvergleich in Bewegung; DX11 nicht geprüft. Ferne Stufen werden nicht seltener
  erneuert als nahe.

**Angepasste Halbkugel (`giAdaptiveHemisphere`, 2026-12-22), ab Werk aus:**
- Die Hälfte der Strahlen einer Sonde bleibt gleichmäßig, die andere geht dorthin, wo im letzten Frame ihr Licht herkam
  (`RcGuideUv`). `RC_IRRADIANCE` merkt sich dafür je Sonde der Stufe 0 das zusammengeführte Licht ihrer 128 Richtungen, mal Kosinus,
  als 64 Paare gegenüberliegender Bins (`RC_RAY_GUIDE`, 16 Wörter). Paare, weil `RcFoldRay` Strahlen auf die Gegenseite klappt:
  so ist die Dichte in jeder Bin aller Stufen konstant, bei jeder Normale.
- Jeder Strahl zählt in den Bins mit 1 / Dichte (in den freien oberen Bytes seines Records). Ohne das überstimmen in den groben
  Stufen Sonden, die zum Licht zielen, jene, die es nicht sehen: zu hell.
- Die MIS-Gewichte der Leuchtkörper bleiben bei der Dichte des gleichmäßigen Strahls. Da die Bins über ihre Strahlen mitteln,
  müssen sich die Gewichte nur zu eins ergänzen. Mit der tatsächlichen Dichte tun sie das nicht mehr, wo Sonden mit
  verschiedener Lenkung sich eine Bin teilen (gerechnet: bis 6,5 % Fehler je Sonde statt 0,4 %).
- Rechnung auf der CPU (`tests/test_gi_adaptive_hemisphere.cpp`, 48 Strahlen je Sonde): Mittelwert gleich (unter 1 %), Rauschen
  bei Fenster 4,1 → 1,7 %, Sonnenfleck 5,6 → 1,8 %, Boden mit Wand 7,9 → 1,9 %. Kaum Gewinn, wo es schon ruhig ist, und keiner bei
  gelisteten Leuchtkörpern (die gezielten Strahlen tragen sie schon). Neues Licht außerhalb der Lenkung: in den ersten Frames etwa
  so unruhig wie bisher, danach ruhiger. Bei nur 16 Strahlen je Sonde an einer harten Schattenkante im Mittel 2,5 % zu hell.
- Weniger Strahlen (`giAdaptiveRayDivisor` 1, 2, 4; `rcRayDivisor`): erst das spart Zeit. Mindestens 32 je Sonde
  (`RC_RAYS_LEAST`); Sonden ohne Verlauf und die gezielten Strahlen zu Leuchtkörpern bleiben bei voller Zahl. Gerechnet mit 192
  Strahlen, Rauschen gleichmäßig → Hälfte → Viertel: Fenster 2,7 → 1,2 → 2,1 %, Sonnenfleck 4,2 → 1,1 → 1,5 %, helle Fläche dicht am
  Boden 5,4 → 4,9 → 6,9 %. Neues Licht in den ersten 8 Frames: Hälfte wie bisher, Viertel bis etwa 1,5-mal so unruhig.
- Zusammen mit der Kürzung bei stabiler Abdeckung (doc/RAYTRACED_REFLECTIONS.md, „Adaptive Abtastung“) kürzt immer nur eine
  von beiden. Gerechnet mit 192 Strahlen, Rauschen Fenster / Sonnenfleck / helle Fläche dicht am Boden: alle Strahlen 2,8 / 3,9 / 4,1 %,
  stabile Abdeckung (Viertel) 4,7 / 5,7 / 9,8 %, dazu die Lenkung 2,0 / 1,4 / 6,7 %, beide Kürzungen zugleich 3,2 / 4,4 / 13,4 %.
- Ohne Wirkung über 1,35 Millionen Halbauflösungs-Texel (4K): dort gibt es keine Records (`RecordsFit`).
- Nicht gemessen: GPU-Zeiten und Flackern im Bild; DX11/FXC nicht geprüft.

### Flecken auf beleuchteten Wänden (2026-12-23)

Auf der weißen Wand neben dem Leuchtquader in Room 2 waberten weiche Flecken, auch bei stehender Kamera. Ohne GI waren
sie weg [M]. Drei Ursachen, zwei Änderungen:

- Eine Sonde zielt höchstens 128 Strahlen je Bild auf Leuchtobjekte. Sie nahm die ersten Texel, die ankamen, also ganze
  Kacheln von wechselnden Stellen, und würfelte die Ziele unabhängig. Jetzt werden die Texel gleichmäßig ausgedünnt und
  die Ziele folgen einer R4-Folge. Einzeln brachte keins von beiden etwas, zusammen 1,81 → 1,06 bei gleicher GPU-Zeit [M].
- Ruht die Szene 0,5 s (Geometrie, Materialien, Lichter, Umgebung), mitteln die Sonden über 0,3 statt 0,1 s
  (`RadianceCascadesCalm`). Bei einer Änderung zählt der alte Verlauf sofort nur noch wie bei 0,1 s. Das Bild selbst
  bleibt bei 0,1 s.
- Die Ersparnis an Strahlen in ruhigen Sonden bleibt: ohne sie 1,05 statt 1,81, aber 1,6 ms mehr GPU-Zeit [M].

| Room 2, Vulkan, Editor [M] | vorher | jetzt |
|---|---|---|
| Schwankung der Wand je 16 x 16 Pixel über 24 Bilder | 2,22 | 0,57 |
| halber Lichtwechsel hinter dem bewegten Leuchtquader | 8,5 Bilder | 8,7 Bilder |

Bewegt sich ständig etwas (Play), bleibt es bei 0,1 s; dann wirkt nur die gleichmäßige Verteilung. In `car` kommt das
Rauschen nicht von Leuchtobjekten, dort hilft nur die längere Mittelung.

Qualitätsstufen (Abstand, Zahl der Entfernungsstufen) folgen, wenn das Verfahren steht.

## Einschränkungen, die bleiben

- Nur diffuses Licht. Scharfe Spiegelungen bleiben bei SSR und Probes [Q4 bestätigt die Grenze].
- Details kleiner als der feinste Sondenabstand gehen verloren; GTAO und Kontaktschatten ergänzen sie.
- Mehrfach reflektiertes Licht kommt aus dem Surface Cache und reagiert langsamer als der erste Sprung.
- „Ohne zeitliche Glättung“ ist möglich, aber sichtbar unruhiger. Sonden (in Ruhe 0,3 s) und Bild werden über je 0,1 s geglättet;
  Lichtänderungen kommen entsprechend verzögert an, in den äußeren Stufen langsamer.
