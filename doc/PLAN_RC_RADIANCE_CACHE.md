# Plan: World Space Radiance Cache für die Radiance Cascades

Stand 2026-12-11, Branch `feature/rc-radiance-cache` (von `main`, fa3cf95). Nur Plan, nichts gebaut.

## Anlass

Room 2, Wand gegenüber dem Emissiv-Block (`wuerfel`, 1 × 3 × 0,48 m, hinter der Lücke der Südwand):
die Wand flimmert, aus der Ferne stärker als aus der Nähe.

Gemessen (Debug-Farben in RC_IRRADIANCE, 2026-12-11):

| Ansicht | Strahlen je Sonde und Bild an der Wand |
|---|---|
| nah an der Wand | ≥ 512 |
| Startkamera (≈ 10 m) | 64–255 |
| hinterer Gang | 16–63 |

Ursache: Jeder Texel in halber Auflösung schießt genau einen Strahl. Eine Sonde bekommt so viele Strahlen,
wie sie Texel bedeckt. Der Block liegt etwa 6 m von der Wand weg, sein Licht landet also in den Kaskaden 1–3.
Dort zählt jeder Bin wenige, zufällig gerichtete Strahlen: Der Block wird mal getroffen, mal verfehlt.

Was nicht hilft (gemessen bzw. nachgelesen):
- Importance Sampling (Branch `feature/rc-importance-sampling`, 83273d5): −35 bis −45 %, fürs Auge nicht sichtbar.
- Eine feste Strahlzahl nach Lumen: Lumen gibt einer Screen-Probe 64 Strahlen. Die Wand hat aus der Ferne schon 64–255.
- Ein Temporal-Clamp (Paket 6): Beide Postmortems nennen Clamping als Flimmerursache.

## Was Lumen macht (UE 5.3, lokal nachgelesen)

Lumen holt Licht von weiter weg nicht aus den eigenen Strahlen der Screen-Probe, sondern aus dem
**World Space Radiance Cache**. Quellen: `LumenRadianceCache.usf`, `LumenRadianceCacheInterpolation.ush`,
`LumenRadianceCacheUpdate.usf`, `LumenScreenProbeTracing.usf`, Cvars in `LumenScreenProbeGather.cpp:406-502`.

- **Aufbau:**
  - 4 Clipmaps zu je 48³ Sonden an einem festen Weltgitter, das mit der Kamera auf ganze Zellen springt.
  - Halbe Ausdehnung 25 m · 2^k, Zelle 1,04 m · 2^k.
  - Jede zweite Sonde von k liegt auf einer Sonde von k+1.
- **Belegung:**
  - Jede Screen-Probe markiert die 8 Sonden um sich in der feinsten Clipmap, die sie enthält.
  - Sonden bleiben über Bilder erhalten und werden nach 8 unbenutzten Bildern frei.
  - Höchstens 16384 Sonden.
- **Inhalt:**
  - 32 × 32 Richtungen (equal-area Oktaeder, R11G11B10) mit 1 Texel Rand.
  - Die Richtungen sind fest, ohne Jitter: Gleiche Szene ergibt den gleichen Wert.
  - Dazu die Trefferweite je Richtung.
- **Auffrischen:**
  - Budget 300 Sonden à 32² pro Bild, gewichtet: nahe Sonden kosten 16, mittlere 4, ferne 1, zusammen 1200 Einheiten.
  - Neue Sonden kommen immer sofort dran.
  - Sonst gilt: am längsten nicht aufgefrischt zuerst, feine Clipmaps vor groben.
  - Kein zeitliches Mischen: Ein neuer Durchlauf ersetzt den alten Wert ganz.
- **Strahlen der Cache-Sonden:**
  - Start an der Sondenmitte, blind bis TMin = √3 · Zelle.
  - Treffer aus Surface Cache bzw. Himmel.
  - BRDF-Importance-Sampling aus den Screen-Probes in der Nähe: bis 64² Strahlen in wichtigen Kacheln.
- **Räumlicher Filter:** Die 6 Nachbarsonden werden mit Verdeckungstest gemittelt, nur für die in diesem Bild aufgefrischten Sonden.
- **Übergabe:**
  - Ein Screen-Probe-Strahl läuft nur bis `2·√3·Zelle` (Clipmap 0: 3,6 m).
  - Was er bis dahin nicht trifft, kommt aus dem Cache.
  - Dafür wird trilinear über die 8 Sonden um den **Strahlursprung** gelesen, je Sonde mit Kugel-Parallaxe:
    Kugel mit Radius 1,5 · TMin, Richtung zum Schnittpunkt, Gewicht T²/(R·cos).
  - Ohne Sichtprüfung; Lumens Tiefentest ist dort abgeschaltet.
  - Clipmap-Wahl hart, ohne Überblendung.

Warum das ruhig ist:
- Feste Richtungen.
- 1024 Strahlen je Sonde.
- Eine Sonde gilt für alle Pixel in ihrer Zelle.
- Der Wert bleibt stehen, bis er neu berechnet wird.

Nachteil: Lichtänderungen kommen erst, wenn die Sonde wieder dran ist, also in Stufen.

## Übertragung auf KROM

Die Radiance Cascades bleiben für das Nahlicht. Der Cache übernimmt das Licht hinter einer festen Weite,
so wie bei Lumen die Screen-Probes nah und der Cache fern arbeiten.

### 1. Cache-Sonden (neuer Pass-Satz im Add-on `radiance_cascades`)
- Clipmaps, Gitter und Zellgröße wie Lumen: 4 × 48³, Zelle 1,04 m · 2^k.
  - Eigene Abweichung: höchstens 4096 statt 16384 Sonden, um Speicher zu sparen.
  - Das ist zu prüfen: Wie viele Sonden markiert Room 2 tatsächlich? Wird es knapp, gehe ich auf Lumens 16384.
- Indirektion (48·4 × 48 × 48 Wörter) wird pro Bild neu belegt. Die Sonden selbst bleiben pro Ansicht erhalten,
  wie die States der Kaskaden heute.
- Markieren: Jede Sonde der Kaskade 0 markiert die 8 Cache-Sonden um sich. Sie entspricht bei uns der Screen-Probe.
- Auffrischen nach Lumens Eimern und Budget (300 · 4 Kosteneinheiten).
  - Strahlen mit `TraceClosest` und `RcHitRadiance` aus dem Strahlenpass, Himmel per `ScFarFieldIrradiance`.
  - Zunächst ohne BRDF-Importance-Sampling, feste 32²-Richtungen.
  - Abweichung von Lumen, ausdrücklich genannt: BVH statt globalem SDF.
- Räumlicher Filter der 6 Nachbarn wie Lumen.
  - Lumens Winkelgrenze 0,2 wirkt im Code als Bogenmaß (Gradangabe im Cvar-Text, aber unumgerechnet übergeben).
  - Ich übernehme den Code-Wert.

### 2. Übergabe in RC_TRACE / RC_MERGE
- Kaskade 0 reicht bis `2·√3·Zelle` der Clipmap am Sondenort.
  - Heute endet sie bei RC_LENGTH = 3,46 Sondenabstände, also 0,87 m bei LOD 0.
  - Mit dem Cache läuft ein Strahl bis 3,6 m, was danach kommt, gilt als „vorbei“.
- RC_MERGE: Der vorbeigelaufene Anteil eines Bins der Kaskade 0 nimmt das Licht des Caches.
  - Gelesen wird am Sondenort in Bin-Richtung, mit Lumens Kugel-Parallaxe.
  - Heute kommt dieser Anteil aus Kaskade 1.
- Die Kaskaden 1–3 bleiben zunächst per Schalter erhalten, damit ich A/B messen kann.
- Fallen sie danach weg, wird das ein eigener PR. Das spart den größten Teil von Merge (≈ 1,2 ms) und viel Speicher.

### 3. Was nicht übernommen wird
- Hardware-Raytracing-Pfad.
- Übersetzungen für Haare und Transluzenz.
- Lumens Visualisierung (ich baue eine eigene Debug-Ansicht über `gi_settings`).

## Schritt 0: vorher abschätzen, ob es sichtbar hilft (vor dem Bau)

Diagnose, kein Einbau:
- In einem Versuch werden die Summen der Kaskaden 1–3 nur sehr langsam erneuert, etwa 2 s statt 0,1 s.
- Das ahmt einen stehenden, gut gemittelten Fernanteil nach, wie ihn der Cache liefern würde.
- Gemessen wird mit `flicker.py` von der Startkamera und mit dem A/B-Skript.

Auswertung:
- **Wird die Wand dabei ruhig** (stärkste Stelle ≤ ¼ des heutigen Werts), kommt das Flimmern aus dem Fernanteil.
  Dann lohnt der Cache.
- **Bleibt sie unruhig**, liegt das Flimmern im Nahanteil der Kaskade 0. Dann bringt der Cache nichts:
  anhalten und berichten.

Der Versuch wird danach vollständig zurückgenommen und nicht committet.

## Kosten (Schätzung, Schritt 0 und Bau messen nach)
- **Strahlen:**
  - Cache: 300 × 1024 ≈ 307 000 Strahlen pro Bild, heute 225 000 Pixelstrahlen.
  - Schätzung: +0,8 bis 1,2 ms Release (Rays heute ≈ 0,8 ms).
- **Fallen die Kaskaden 1–3 weg:** Merge −1 ms, Speicher deutlich weniger.
- **Speicher Cache bei 4096 Sonden:**
  - Atlas 34² × 4 B ≈ 19 MB, Tiefe ≈ 8 MB.
  - Indirektion 1,7 MB.
  - Pro Ansicht, je nach Lösung: Speichertestgrenzen 170/250 MB prüfen.

## Risiken
- **Verzögerung bei Lichtänderungen:**
  - Ein bewegter Emissiv-Block erscheint im Fernanteil erst, wenn die Sonden wieder dran sind.
  - Room 2 mit etwa 1000–2000 nahen Sonden bei 75 nahen Sonden pro Bild: 15–30 Bilder.
  - Das kann sichtbar nachziehen. Messen mit `lag.py` (Fall W) und mit fahrendem Würfel.
- **Licht durch dünne Wände:** Lumen interpoliert trilinear ohne Sichtprüfung. Bei 1-m-Zellen kann Licht durch
  dünne Wände kommen (vgl. `doc/RECHERCHE_RC_LECK.md`). Prüfen an der Nordwand des Flurs und an der Südwand-Lücke.
- **Gitterflecken:** Lumen dämpft sie mit der Kugel-Parallaxe. Prüfen an Rampe, Treppe und Ecken.
- **Harter Clipmap-Wechsel:** Kante in Kamerarichtung möglich. Prüfen beim Fahren.

## Abnahme
1. Wand Startkamera: stärkste Stelle und oberste 10 % mindestens auf ½, Ziel ¼ (Vulkan und DX11, Belichtung EV 3 fest,
   Original zweimal als Rauschmaß).
2. Helligkeit im Mittel innerhalb des Rauschens Original/Original.
3. Keine neuen Lecks oder Flecken: Room 2 (Flur, Nordwand, Südwand-Lücke, Rampe, Treppe, Raum), Room 0, car.
4. Bewegung: `lag.py` nicht schlechter als heute. Ein bewegter Emissiv-Block darf höchstens so lange nachziehen
   wie heute, sonst berichten.
5. Kosten Release Vulkan/DX11 gemessen und genannt.
6. Erst danach sieht der Nutzer es an. Commit/PR nur nach Freigabe.

## Ablauf
1. Schritt 0 (Diagnose). Ergebnis berichten, dann Freigabe für den Bau.
2. Bau im Worktree auf `feature/rc-radiance-cache`, Debug-Build -j2.
3. Kontrolltest: Debug-Ansicht der Cache-Sonden, Richtungen und Helligkeit gegen die Kaskaden.
4. Messen nach der Abnahme oben. Bei Zielverfehlung anhalten, kein Feintuning.
5. Nutzer schaut, danach PR (englisch).
