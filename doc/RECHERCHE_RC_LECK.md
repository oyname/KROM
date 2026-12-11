# Recherche: Lichtleck und Kameraabhängigkeit bei Split Radiance Cascades

Stand 10.12.2026. Nur Recherche und Offline-Rechnung, nichts gebaut. Gehört zu
[PLAN_RC_WANDLECK.md](PLAN_RC_WANDLECK.md).

Kennzeichen: **[Q]** steht so in der Quelle, **[M]** gemessen oder nachgerechnet,
**[A]** eigene Einschätzung.

## 1. Die Frage

Der Nutzer: Licht kommt durch eine Wand oder nicht; es darf nicht davon
abhängen, wo die Kamera steht. In KROM wird die Flurwand hinter der Tür aus der
Ferne bis 12-mal heller als aus der Nähe. Option C (Lumens Mindest-Strahlweg)
senkt das, lässt aber einen Rest von 2,5-fach [M].

Gesucht: Wie vermeiden bekannte Verfahren, dass grobe Sonden Licht durch Wände
tragen? Und warum hängt es bei uns von der Kamera ab?

### Nachtrag: Wird Energie erhöht? Woher kommt das Licht? [M]

Frage des Nutzers: Das Licht komme durch eine Öffnung und werde dann irgendwie
verstärkt. Nachgerechnet am Dump seiner Kamera (`energy.py`):

- **Die Hochrechnungen sind unbeteiligt:** `light /= 1 - passed` im Merge und die
  Normierung über bekannte Richtungen in der Ausgabe ändern am Fleck nichts
  (0,1272 in allen vier Kombinationen; alle Richtungen sind bekannt).
- **Herkunft:** 0,093 von 0,127 kommen aus der eigenen Strecke von Kaskade 1
  (1,6–6,4 m), 0,032 aus Kaskade 3. Die stärksten Richtungen zeigen nach −z, also
  vom Fleck weg über den Flur.
- **Die Eltern, die das bringen:** drei Zellen der Kaskade 1 im Raum hinter der
  Wand (Ursprünge x −4,9…−2,6, z −9,1…−7,8). Ihre Strahlen nach −z treffen zu
  97–100 % die **Raumseite derselben Wand** (z −10). Der Merge setzt deren Licht
  in den Flur. **Berichtigt:** Direkte Sonne ist es nicht. Die Sonne steht
  waagerecht, die 4 m hohe Südwand des Raums beschattet die Stelle. Hell ist die
  Raumseite, weil der Raum oben offen ist (Himmel, IBL 0,5) und viel heller als
  der Flur.
- **Rolle der Öffnung:** Diese Raumflächen sind nur deshalb Strahlursprünge, weil
  die Kamera sie durch die Tür sieht. Aus der Nähe (Kamera x 2,5) blickt man
  durch die Tür an eine andere Stelle des Raums, dort entstehen keine solchen
  Sonden. Daher hängt der Fleck vom Kamerastandort ab.

Es wird also keine Energie vervielfacht. Die helle Raumseite der eigenen Wand
wird über die groben Sonden auf die dunkle Flurseite kopiert. Die Wand (0,5 m) ist dünn
im Verhältnis zu den Zellen (2 m in Kaskade 1 auf Stufe 2). Das ist genau die
Grenze aus Q4, Abschnitt 8.1.

### Gegenprobe: dicke Wand (Nutzer, 10.12.) [M]

Der Nutzer hat „Wand Nord Links“ in der Projektkopie des Debug-Editors auf 7,5 m
Dicke gesetzt (z −10,5 bis −3,0). Gemessen auf dem festen Weg fern, nah, fern
(`run_path.py`), Fleck x −4,5:

| | fern frisch | fern nach Umweg | nah |
|---|---|---|---|
| dünne Wand, heutiger Shader | 0,032 | 0,083 | 0,011 |
| dicke Wand, heutiger Shader | 0,014 | 0,017 | 0,011 |
| dicke Wand, Option C | 0,008 | 0,009 | 0,010 |

Das bestätigt die Ursache: Liegt die helle Raumseite weiter weg als eine grobe
Zelle, verschwindet der Fleck. Eine dicke Wand ist aber nur eine Abhilfe in der
Szene, kein Fix in der Engine.

### Versuch Bilinear Fix auf der GPU (10.12. abends) [M]

Gebaut nur im eigenen Debug-Editor (DX11, x64-Debug), danach Shader und C++
zurückgesetzt:
- **RC_TRACE:** Jeder Strahl, der seine Strecke der Kaskade c ohne Treffer
  durchläuft, prüft von seinem echten Ursprung aus mit `TraceAny` die Strecke
  zum Intervallbeginn jeder der 8 Eltern-Sonden (Schwerpunkt der Ursprünge der
  Eltern-Sonde + Richtung · `RcEnd(c)`). Er zählt, welche Eltern er sieht.
- **RC_MERGE:** Das Gewicht jedes Elternteils wird mit dem Anteil der Strahlen
  dieses Bildes multipliziert, die ihn sehen. Ohne sichtbare Eltern gibt es kein
  Licht von jenseits und keine Hochrechnung.
- **Puffer:** Schwerpunkte und Zähler liegen in einem vergrößerten `gBins`
  (+29 MB). Es gibt keinen Verlauf für die Sichtanteile.

Fleck x −4,5, Szene mit dünner Wand, Weg fern → nah → fern:

| | fern frisch | fern nach Umweg | nah | GPU RC gesamt | davon Strahlen |
|---|---|---|---|---|---|
| heute | 0,032 | 0,083 | 0,011 | 2,1 ms | 0,65 ms |
| Bilinear Fix | 0,014 | 0,021 | 0,012 | 11,4 ms | 8,95 ms |

- **Leck:** viermal kleiner, aber nicht weg. Fern ist der Fleck 1,2- bis 1,8-mal
  so hell wie nah, die Abhängigkeit vom Kameraweg liegt bei 50 %.
- **Kontrollpunkte nah:** unverändert (−17 … +4 %).
- **Kosten:** +9,3 ms im Debug-Build. Allein die Sichtstrahlen kosten das
  13-Fache aller bisherigen Strahlen. Das liegt weit über der Abnahme (A9:
  ≤ +0,3 ms).
- **Vermutlicher Rest [A]:** Grobe Eltern (Kaskade 2/3, 4–8 m) haben Ursprünge
  auf beiden Wandseiten. Ihr Schwerpunkt liegt dann sichtbar auf der Flurseite,
  ihr Licht stammt aber auch von der Raumseite. Das ist die Grenze aus
  raw-native (Kinder-Texel beidseits der Wand) und hier nicht gemessen.
- **Bilder:** Die Gesamthelligkeit der Bilder weicht durch die Auto-Exposure ab;
  maßgeblich sind die Messwerte.

**Folge:** Der Bilinear Fix in dieser Form scheidet aus (Kosten, Restleck).
Hier angehalten.

### Gegenprobe: hoher Block hinter der Wand (Nutzer) [M]

Der Nutzer hat „Plattform West“ zu einem Block von 4 × 9,3 × 4 m gemacht
(x −8…−4, z −9,3…−5,3), 0,7 m hinter der Raumseite der Wand. Heutiger Shader,
Weg fern → nah → fern:

| | fern frisch | fern nach Umweg | nah |
|---|---|---|---|
| ohne Block | 0,032 | 0,083 | 0,011 |
| mit Block | 0,088 | 0,092 | 0,010 |

- Der Fleck bleibt und ist jetzt schon nach dem Start hell.
- Am Fleck kommen die Eltern im Raum jetzt von der Ostseite des Blocks
  (x −4,0, z −8,5…−7,8). Die Kamera sieht diese Fläche durch die Tür. Ihre
  Strahlen treffen die Raumseite der Wand bei x −4…−1,5.
- Wo die Kamera durch die Öffnung Flächen hinter der Wand sieht, entstehen
  dort Sonden. Deren Licht wird in den Flur gemischt.

### Woher der Rest kommt (Dump der Nutzer-Kamera, dünne Wand) [M]

`rest.py`, `rest2.py`. Die Eltern-Sonden sind nach der Lage ihrer Ursprünge
eingeteilt: nur Raum, nur Flur, beide Seiten.

| Fleck x −4,5 | Wert |
|---|---|
| heute, fern | 0,127 |
| ohne Eltern nur im Raum | 0,0205 |
| zusätzlich ohne Eltern mit beiden Seiten | 0,0240 |
| nah, Stufe 0 (Kamera 3 m vor der Wand) | 0,0106 |
| nah, Stufe 1 (Kamera x 2,5) | 0,0107 |

- Eltern mit Ursprüngen auf beiden Seiten tragen den Rest **nicht**.
- Der Rest von rund 0,02 stammt zu 0,022 aus Kaskade 3 (Strecke ab 25,6 m) von
  Sonden, die ganz im Flur liegen. So weit kommen Strahlen nur durch Öffnungen
  ins Freie. Der Fleck selbst sieht durch die Lücke in der Südwand
  (x −6,1…−5,3) wirklich Himmel. Die groben Flur-Sonden (8 m) sehen die Lücke
  und den Himmel aber auch in Richtungen, in denen der Fleck auf Wand blickt
  (Parallaxe). Das ist das „Licht durch eine Öffnung“, das der Nutzer vermutet hat.
- Mit Option C verschwindet genau dieser Teil: An der Nutzer-Ansicht gab C ohne
  Raum-Eltern 0,0116, also den Nahwert.

**Damit gibt es zwei getrennte Fehler:**
1. **Öffnung/Parallaxe:** Option C (Lumen) behebt ihn.
2. **Raumseite der Wand:** Option C behebt ihn nicht, ein Sichttest schon.
   In der Form je Strahl ist der Sichttest aber zu teuer.

### Offline: Option C + Sichttest je Sondenpaar [M]

Dumps aus dem Debug-Editor mit Option C (`RC_LENGTH` 3,4641, Shader danach
zurückgesetzt), dünne Wand, kein Block. `pair.py` / `pair_run.py` rechnen den
Merge nach. Jede Eltern-Sonde geht mit ihrem Gewicht × Sichtbarkeit ein. Die
Sichtbarkeit wird einmal je Paar aus Kind- und Eltern-Sonde bestimmt, nicht je
Strahl:
- `centroid`: 1 Strahl von Schwerpunkt zu Schwerpunkt (je 5 cm vor der Fläche)
- `orig2cent`: 16 Kind-Ursprünge zum Eltern-Schwerpunkt, Anteil
- `orig2orig`: 16 × 16 Ursprünge, Anteil

Sieht eine Sonde keinen Elternteil, kommt nichts von jenseits dazu, und es wird
nicht hochgerechnet.

| Punkt | nah (C, ohne Test) | fern frisch C | + Test (centroid) | fern nach Umweg C | + Test | Nutzer-Ansicht C | + Test |
|---|---|---|---|---|---|---|---|
| Fleck x −4,5 | 0,0104 | 0,0112 | 0,0092 | 0,0130 | 0,0086 | 0,0111 (Stufe 1) | 0,0096 |
| Wand x −5,5 | 0,0125 | 0,0105 | 0,0086 | 0,0129 | 0,0089 | **0,0297** | **0,0097** |
| Wand x −2,5 | 0,0065 | 0,0035 | 0,0037 | 0,0059 | 0,0060 | 0,0071 | 0,0068 |
| Flurboden | 0,0226 | 0,0142 | 0,0142 | 0,0200 | 0,0200 | 0,0202 | 0,0202 |
| Decke | 0,0109 | 0,0064 | 0,0064 | 0,0089 | 0,0089 | 0,0116 | 0,0116 |
| Südwand | 0,0162 | 0,0046 | 0,0046 | 0,0101 | 0,0101 | 0,0148 | 0,0148 |
| Westwand | 0,0057 | 0,0018 | 0,0016 | 0,0038 | 0,0035 | 0,0055 | 0,0050 |

- **Fleck:** Mit C und Paartest liegt die Wand aus jeder gemessenen Ansicht bei
  0,0086–0,0102 (nah 0,0104–0,0125). Abhängigkeit vom Kameraweg am Fleck 7 %
  (A4 ≤ 15 % erfüllt).
- **Varianten:** Die drei Fassungen des Tests unterscheiden sich kaum. Der
  billigste (1 Strahl je Paar) reicht hier.
- **Ohne C** reicht der Paartest nicht: Fleck fern 0,127 → 0,023–0,036, weil der
  Teil durch die Öffnung bleibt.
- **Nebenwirkung:** Die Südwand wird aus der Nähe heller: 0,0162 → 0,0189
  (+17 %, A7 verlangt ≤ 5 %). Ursache nicht untersucht.
- **Weiter offen:** Teile des Flurs (Südwand, Decke, Westwand) sind direkt nach
  dem Start fern 2- bis 3-mal dunkler als nach dem Umweg. Das kommt nicht vom
  Test, es ist schon heute so (Verlauf, eigenes Thema).
- **Kosten [A]:** 1 Sichtstrahl je Kind-Sonde und Eltern-Sonde, also höchstens
  (4096 + 2048 + 512) × 8 ≈ 53 000 je Bild. Die heutigen Strahlen sind bis
  ~226 000 (halbe Auflösung). Geschätzt +0,1–0,3 ms, dazu ein Durchgang für die
  Schwerpunkte. Auf der GPU nicht gemessen.
- **Bekanntes Risiko:** raw-native fand diesen groben Test je nach Lage des
  Gitters undicht (9,9–37 %). Gemessen ist hier nur an 4 Kamerastellen in
  Room 2. `Room 0` und `car` fehlen.

### GPU-Versuch: Option C + Sichttest je Sondenpaar (10.12.) [M]

Gebaut nur im eigenen Debug-Editor (DX11, x64-Debug). Shader und C++ wurden
direkt nach dem Start zurückgesetzt.
- **Option C:** `RC_LENGTH` 3,4641.
- **RC_COUNT:** sammelt je Sonde den Schwerpunkt ihrer Ursprünge (5 cm vor der
  Fläche).
- **RC_CHAIN:** Ein Thread je Sonde der Kaskaden 0–2 prüft mit je einem
  `TraceAny` die Strecke Schwerpunkt → Schwerpunkt jeder der 8 Eltern. Das
  Ergebnis sind 8 Bits je Sonde.
- **RC_MERGE:** nimmt nur gesehene Eltern. Sind alle verdeckt, kommt nichts von
  jenseits dazu, ohne Hochrechnung.
- **Puffer:** `gBins` + 5 Wörter je Sonde (+0,14 MB).

Weg fern → nah → fern (dünne Wand, kein Block) und die Nutzer-Ansicht:

| Punkt | heute fern frisch / Umweg / nah | C + Paartest fern frisch / Umweg / nah |
|---|---|---|
| Fleck x −4,5 | 0,032 / 0,083 / 0,011 | 0,0056 / 0,0105 / 0,0102 |
| Wand x −5,5 | 0,032 / 0,079 / 0,011 | 0,0077 / 0,0092 / 0,0118 |
| Wand x −2,5 | 0,0032 / 0,0060 / 0,0071 | 0,0042 / 0,0057 / 0,0066 |
| Flurboden | 0,022 / 0,025 / 0,022 | 0,018 / 0,016 / 0,021 |
| Decke | 0,0049 / 0,0065 / 0,0126 | 0,0066 / 0,0061 / 0,0118 |
| Südwand | 0,0068 / 0,013 / 0,016 | 0,0059 / 0,0100 / **0,0216** |
| Westwand | 0,0031 / 0,0059 / 0,0050 | 0,0014 / 0,0032 / 0,0052 |

Nutzer-Ansicht (8,64; 1,48; −15,13): Wand x −5,5 **0,0098** (nur C: 0,029,
heute 0,13), x −4,5 0,0068, x −2,5 0,0045.

- **Fleck:** weg. Nach dem Umweg und in der Nutzer-Ansicht liegt die Wand auf
  dem Nahwert.
- **Direkt nach dem Start** ist sie fern dunkler (0,0056). Das ist der schon
  bestehende Start-Effekt im ganzen Flur (Westwand heute 0,0031 → 0,0059).
- **GPU:** RC 2,14 → 3,46 ms (Debug). Der Teil `Probes` steigt von 0,34 auf
  1,69 ms (Schwerpunkt-Atomics in RC_COUNT und Sichtstrahlen in RC_CHAIN).
  Strahlen und Merge unverändert. Die Abnahme A9 (≤ +0,3 ms) ist im Debug-Build
  verfehlt, Release ist nicht gemessen.
- **Südwand nah heller:** 0,016 → 0,022 (+34 %; offline +17 %). A7 nicht
  erfüllt, Ursache offen.
- **Nicht geprüft:** `Room 0`, `car`, Flackern in Bewegung, Vulkan, Release.
- **Bild:** `paartest_vergleich.png` im Scratchpad.
- **Sichtprüfung des Nutzers: neue dunkle Flecken.** Sie liegen an Kanten von
  Rampe, Plattform und Treppenstufen: entlang der Oberkante und als Punktreihe
  auf der Rampe. Bei gleicher Kamera mit dem normalen Shader sind sie nicht da
  (`flecken_rampe.png`), also kommen sie vom Paartest.
- **Vermutete Ursache [A]:** Eine Zelle an einer Außenkante enthält Ursprünge
  von zwei Flächen (z. B. Oberseite und Seite). Ihr Schwerpunkt liegt dann im
  Inneren des Körpers. Der Prüfstrahl startet im Körper, alle Eltern gelten als
  verdeckt, und es kommt kein Licht von jenseits. Meine Kontrollpunkte lagen
  nicht an solchen Kanten.
- **Folge:** Der Paartest vom Schwerpunkt aus ist so nicht brauchbar.

### GPU-Versuch 2: Paartest mit Rückfall (10.12.) [M]

Änderung gegenüber Versuch 1:
- **Rückfall:** Sieht eine Sonde keine einzige Eltern-Sonde, mischt sie alle
  wie heute. Das ist DDGI-artig und ersetzt die Regel „dann nichts“.
- **Schwerpunkte:** relativ zur Zellecke gespeichert, sonst laufen die
  int-Summen in großen Szenen über.

Selbst geprüft, mit Vergleich zum Original (Bilder im Scratchpad:
`pair2_vs_orig.png`, `sued_cmp.png`, `scenes_cmp.png`):

| Prüfung | Original | Versuch 2 |
|---|---|---|
| Flurwand x −4,5, Nutzer-Ansichten 1 / 2 | 0,13 / 0,096 | **0,011 / 0,010** |
| Fleck auf dem Weg fern / nah / fern nach Umweg | 0,032 / 0,011 / 0,083 | 0,0073 / 0,0109 / 0,0119 |
| Rampe, Plattform, Treppe | sauber | sauber (keine Kantenflecken mehr) |
| Südwand x −6,2 am Durchgang, Stufe 1 (Bezug Stufe 0: 0,012–0,015) | 0,0155 | 0,0198–0,021 (+30–40 %) |
| Südwand x −7,5, Stufe 1 | 0,0085 | 0,0073 |
| Südwand im Bild | – | kein sichtbarer Unterschied |
| `Room 0`, RC gesamt | 2,1 ms | 3,2 ms |
| **`car`, RC gesamt** | **2,7 ms** | **110 ms** |

- **car-Kosten:** Ohne die Prüfstrahlen kostet der Teil `Probes` 1,4 ms. Die
  100 ms kommen also von den Strahlen selbst.
- **Vermutung [A]:** Die Strecken von Schwerpunkt zu Schwerpunkt laufen 5 cm
  über großen Flächen parallel zur Fläche. Dabei durchqueren sie sehr viele
  BVH-Knoten. Normale Strahlen verlassen die Fläche sofort.
- **Ergebnis:** Versuch 2 löst das Leck ohne Kantenflecken, ist aber in großen
  Szenen unbrauchbar teuer. Dazu ist die Südwand am Durchgang aus der Nähe
  heller. Der Schwerpunkt-Paartest ist damit an einem Zielkonflikt; nicht
  weiter feinjustiert.

## 2. Warum es von der Kamera abhängt

Das liegt am Verfahren selbst, nicht an unserer Umsetzung:

- **Split RC** wählt die Sondenstufe nach dem Chebyshev-Abstand zur Kamera; Sonden
  einer Stufe mischen nur mit Sonden derselben Stufe [Q: Freeman/Sannikov/
  Pitt-Francis 2026, Abschnitt 4.1].
- **SHaRC** (NVIDIA) macht es genauso: Zellgröße aus `log2(Abstand zur Kamera)`
  (`GetLevel`, `HashGridCommon.h`) [Q].
- **Lumen**: Clipmaps des Radiance Cache um die Kamera [Q: UE 5.3, `GetRadianceProbeClipmap`].

Wenn der Merge ein Leck hat, ist es deshalb immer kameraabhängig: Je größer die
Zellen, desto weiter reichen sie hinter die Wand. Das Ziel ist also kein anderes
LOD-Schema, sondern **ein Merge, der auf jeder Stufe dicht ist**. Danach ändert
die Stufe nur noch die Schärfe, aber nicht mehr, ob Licht durchkommt [A].

## 3. Was die Quellen sagen

| Verfahren | Schutz gegen Licht durch Wände | Passt auf KROM? |
|---|---|---|
| **Split RC (Paper, Q4)** | Keiner im Merge. Die Autoren nennen genau unser Fehlerbild als Grenze: Lecks durch Interpolation beim Merge, besonders bei Geometrie unter dem Sondenabstand; „Aufhellung von Schatten“ in ihrer Abb. 10 [Q, Abschnitte 7 und 8.1]. Als Abhilfe gegen Lecks bei Interpolation nennen sie nur allgemein: nur mit Sonden interpolieren, die vom Punkt aus sichtbar sind (DDGI) [Q, Abschnitt 3.1]. | Unser Bau ist hier paper-treu. Das Paper löst den Fehler nicht. |
| **Radiance Cascades, „Bilinear Fix“** (Sannikov 2023; Osborne/Sannikov 2024) | Strahl je Eltern-Sonde vom Kind zum Intervallbeginn des Elternteils, dann gewichtet mischen. Die Verdeckung der groben Kaskade gilt so auch für das Kind [Q]. In 2D 4-mal so viele Strahlen [Q]. | Ja, der direkte RC-Weg. Offline nachgerechnet, siehe 4. |
| **CPU-Referenz (destructible-voxel-engine PR 12)** | Bilinear Fix mit Überlappung der Intervalle: Leck an einer 1-Voxel-Wand 0 statt 1,4 % [Q]; rund 3,5-mal so viele Strahlen [Q]. | Bestätigt den Bilinear Fix in 3D, Hobbyprojekt. |
| **raw-native PR 233** (3D World-Space RC) | Sichtstrecke je Sondenpaar; 0,09 % Leck an einer Stelle, an vier anderen Gitterlagen 9,9–37 % [Q]. Volle Bilinear-Fix-Variante dort 44 % Leck, weil die Kinder-Texel beidseits der dünnen Wand liegen [Q]. | Warnung: Ein Test je Sondenpaar reicht nicht. |
| **Lumen (UE 5.3)** | Screen Probe verfolgt erst `TMin + Zelle·√3` selbst, dann trilinear die Weltsonden um den Pixel mit Kugel-Parallaxe, **ohne Sichttest** [Q: `LumenRadianceCacheInterpolation.ush` 188–203, 233–300, 303ff.]. Ein Tiefentest an der Stelle ist im Code vorhanden, aber abgeschaltet („needs more work“) [Q, Z. 257]. | Das ist Option C. Lumen hat also dieselbe Lücke und begrenzt sie nur über den Abstand [A]. |
| **AMD GI-1.0 / Brixelizer GI** | Screen Probes auf der sichtbaren Fläche lecken nicht, Weltsonden schon; der Welt-Cache wird nur für zweite Treffer genutzt [Q]. | Entspricht unserem alten Screen-Probe-Weg. |
| **DDGI** | Tiefe und Tiefe² je Sonde, Chebyshev-Gewicht; Sonden in Wänden werden abgeschaltet oder verschoben [Q]. | Braucht Punkt-Sonden. Bei uns als Option A gescheitert, weil eine Zellsonde viele Ursprünge hat [M]. |
| **SHaRC (NVIDIA)** | Schlüssel aus Position, Stufe und **Vorzeichen der Normalen** (`HASH_GRID_USE_NORMALS`, Standard an) [Q]. Gegenüberliegende Wandseiten in einer Zelle sind so getrennte Einträge. | Hilft nur gegen „beide Wandseiten in einer Zelle“, nicht gegen Eltern hinter der Wand [A]. |
| **Unity Adaptive Probe Volumes** | Gültigkeit beim Backen, Verschieben ungültiger Sonden, Rendering Layers je Raum, Adjustment Volumes von Hand [Q]. | Gebacken und von Hand; passt nicht zu dynamischer GI [A]. |

## 4. Nachrechnung des Bilinear Fix für unsere Zellsonden [M]

Gleiche Box-Modell-Rechnung wie für Option A (`sim_a.py`, Szene und Kamera des
Nutzers; 169 von 172 Sonden stimmen mit der GPU überein). Referenz ist die
Engine aus der Nähe (Kamera x 2,5).

**Berichtigung:** Der „exakte Sichttest“ im Plan vom Nachmittag (Fleck 0,103) war
ein Fehler meiner Simulation. Der Prüfstrahl startete genau auf der Wandfläche
und lief deshalb durch die Wand. Mit Start 3 cm vor der Fläche sieht es so aus:

| Punkt | nah (Ref.) | fern heute | Sichttest vom Schwerpunkt | **Bilinear Fix je Ursprung** |
|---|---|---|---|---|
| Fleck x −4,5 | 0,0100 | 0,127 | 0,0079 | **0,0139** |
| Wand x −5,5 | 0,0105 | 0,118 | 0,0088 | **0,0146** |
| Wand x −5,8 y 0,8 | 0,0106 | 0,102 | 0,0093 | **0,0147** |
| Flurboden (−3,5; −13,8) | 0,0204 | 0,0185 | 0,0099 | 0,0125 |
| Decke (−5,5; −14,0) | 0,0123 | 0,0088 | 0,0046 | 0,0072 |
| Südwand (−6,2; −16,4) | 0,0150 | 0,0145 | 0,0129 | 0,0164 |
| Westwand (−9,1; 1,7; −11,1) | 0,0048 | 0,0081 | 0,0045 | 0,0051 |

„Bilinear Fix je Ursprung“: Für jede Eltern-Sonde und Richtung zählt der Anteil
von 16 Strahlursprüngen der Kind-Sonde, die den Intervallbeginn des Elternteils
sehen. Mit diesem Anteil geht der Elternteil ein.

- Das Leck ist weg (0,127 → 0,014). Fern zu nah liegt bei 1,4, also im selben
  Rahmen wie an Stellen ohne Leck heute (0,7–1,7).
- Flurboden und Decke werden dunkler als heute (0,6-fach). Ob das richtig ist
  oder Licht fehlt, lässt sich offline nicht entscheiden [A].
- Ein einziger Test vom Schwerpunkt aus verdunkelt überall zu stark (Flurboden
  0,0099). Es braucht die echten Ursprünge, wie die Warnung aus raw-native.

## 5. Bewertung [A]

1. **Bilinear Fix je Ursprung**: der einzige Weg aus der RC-Literatur, der das
   Leck strukturell schließt, auf jeder Stufe. Er hat ein bekanntes Vorbild und
   in der Rechnung die passenden Zahlen.
   - **Kosten:** je Merge-Richtung bis 8 zusätzliche Sichtstrahlen (Kaskaden 0–2).
     Auf der GPU wäre das ein zufälliger Ursprung je Bild mit Verlauf; das könnte
     neues Rauschen bringen.
   - **Offen:** Rauschen, GPU-Zeit (GTX 1660), Speicher für Ursprünge, `Room 0`, `car`.
2. **Option C (Lumen)**: allein nicht genug, wie gemessen. Lumen selbst hat keinen
   Sichttest an dieser Stelle. Kann mit 1 kombiniert werden.
3. **Screen Probes** (Lumen-Nahfeld, GI-1.0): lecken nicht, liegen in KROM schon
   hinter einem Schalter, hatten aber das Flimmern aus dem Post-Mortem.
4. **Nicht empfohlen:** Option A (Schwerpunkt mit Tiefen), ein Sichttest je
   Sondenpaar, gebackene Gültigkeit (Unity) und LOD-Abbau.

Nächster Schritt nur nach Freigabe: Bilinear Fix als Versuch im eigenen
Debug-Editor messen. Danach Shader zurücksetzen und die Abnahme aus dem Plan
(A1–A11) anlegen.

## Quellen

- Freeman, Sannikov, Pitt-Francis: *Split Radiance Cascades*, arXiv 2607.20384v2,
  Abschnitte 3.1, 4.1, 7, 8.1 (gelesen am 10.12.)
- Sannikov: *Radiance Cascades* (2023); Osborne, Sannikov (2024), Bilinear Fix,
  laut Zusammenfassung im Q4-Literaturteil
- UE 5.3 lokal: `LumenRadianceCacheInterpolation.ush`, `LumenScreenProbeTracing.usf`
- https://github.com/HiroSakuraba/destructible-voxel-engine/pull/12
- https://github.com/HarperZ9/raw-native/pull/233
- https://github.com/pmndrs/gi/blob/main/docs/radiance-cascades/divergence.md
- https://github.com/NVIDIA-RTX/SHARC (`HashGridCommon.h`, `SharcCommon.h`)
- AMD GI-1.0: https://gpuopen.com/download/GPUOpen2022_GI1_0.pdf
- DDGI: https://cim.mcgill.ca/~derek/files/DDGI-lowres.pdf
- Unity APV: https://docs.unity3d.com/Manual/urp/probevolumes-troubleshoot-light-leaks.html

### Kostenursache Paartest in car (10.12.) [M]

Gemessen mit Varianten im eigenen Debug-Editor, Shader jeweils sofort
zurückgesetzt. Spalte „RC Probes“ = GPU-Zeit des Teils `Probes` in `car`:

| Variante | RC Probes |
|---|---|
| Original | 0,41 ms |
| Schwerpunkte summieren, keine Prüfstrahlen | 1,4 ms |
| Prüfstrahlen nur Kaskade 0 / 1 / 2 | 60 / 24 / 25 ms |
| alle Kaskaden, 50 cm statt 5 cm vor der Fläche | 70 ms |
| alle Kaskaden, `TraceClosest` statt `TraceAny` | 81 ms (Bild 62 ms CPU) |

- **Arbeit je Strahl:** Gezählt im Shader (Kaskade 1/2, car und Room 2 gleich):
  ~5 BVH-Knoten und < 1 Dreieckstest je Prüfstrahl, Strecken im Median 4–7 m.
- **Folge:** Die Kosten kommen nicht von langen oder flachen Strecken und nicht
  von `TraceAny`. Sie hängen auch nicht an der Zahl der Sonden: Kaskade 2 hat
  262 Sonden und kostet so viel wie Kaskade 1 mit 875. Die genaue Ursache ist
  nicht gefunden.
- **Vermutung [A]:** ein Effekt der Ausführung (ein Strahl-Thread je Sonde,
  Bindung oder Stapel des Tracers) statt der Strahlarbeit.

### Lumens Weg ohne neue Strahlen [Q]

Vortrag Daniel Wright (Lumen Final Gather) und `LumenRadianceCache.usf` (UE 5.3,
Zeilen ~960–1000), räumlicher Filter zwischen Weltsonden:
- **Problem:** Lumen nennt genau unser Problem: Die Nachbarsonde kann hinter
  einer Wand liegen.
- **Verworfen:** Den Weg neu zu verfolgen, ist zu teuer.
- **Lumens Test:**
  - Testpunkt: X = Nachbar + 2·max(TMin, Zellradius)·Richtung.
  - Abgleich: die eigene gespeicherte Tiefe in Richtung von X.
  - Ist die eigene Tiefe kleiner als |X − eigene Sonde|, fällt der Nachbar für
    diese Richtung weg.
  - Kosten: keine neuen Strahlen, nur ein Lesezugriff.
- **Für KROM:** im RC_MERGE je Richtung und Eltern-Sonde. Voraussetzung ist eine
  Tiefe je Richtung (Bin) der Kind-Sonde. Die Bins speichern heute nur Licht,
  Strahlzahl und den Anteil „durchgelaufen“.

### Offline: Option C + Lumens Tiefentest (10.12.) [M]

`lumen.py` im Scratchpad. RC_MERGE nachgerechnet:
- **Test:** Je Richtung d und Eltern-Sonde ein Testpunkt X = Eltern-Schwerpunkt
  + r·d. Der Elternteil zählt, wenn die gespeicherte mittlere Treffertiefe der
  Kind-Sonde in Richtung X mindestens |X − Kind-Schwerpunkt| beträgt.
- **Fehlende Tiefe:** Ein Bin ohne Strahlen (Richtung hinter der Fläche) gilt
  als verdeckt.
- **Rückfall:** Sieht die Richtung keinen Elternteil, werden alle gemischt.
- **Tiefe:** aus den Ursprüngen der Sonde mit dem Kastenmodell gerechnet. Auf
  der GPU wäre das 1 Wort je Bin aus den vorhandenen Strahlen; neue Strahlen
  braucht es nicht.

Bezug: Stufe 0 aus der Nähe (Original-Shader, GPU): Fleck 0,0096, x −5,5
0,0111, x −2,5 0,0055, Boden 0,0201, Decke 0,0103, Südwand 0,0113,
Westwand 0,0041.

Mit Testabstand r = halbe Diagonale der Eltern-Zelle (`cell`):

| Punkt | nah: nur C / mit Test | Nutzer-Ansicht | fern frisch | fern nach Umweg |
|---|---|---|---|---|
| Fleck x −4,5 | 0,0104 / 0,0105 | 0,0111 → 0,0102 | 0,0112 → 0,0100 | 0,0130 → 0,0095 |
| Wand x −5,5 | 0,0125 / 0,0125 | **0,0297 → 0,0105** | 0,0105 → 0,0091 | 0,0129 → 0,0096 |
| Boden | 0,0226 / 0,0226 | 0,0202 → 0,0202 | 0,0142 → 0,0142 | 0,0200 → 0,0200 |
| Decke | 0,0109 / 0,0105 | 0,0116 → 0,0114 | 0,0064 → 0,0063 | 0,0089 → 0,0089 |
| Südwand | 0,0162 / 0,0161 | 0,0148 → 0,0151 | 0,0046 → 0,0046 | 0,0101 → 0,0102 |
| Westwand | 0,0057 / 0,0057 | 0,0055 → 0,0053 | 0,0018 → 0,0017 | 0,0038 → 0,0037 |

- **Flurwand:** in allen vier Ansichten 0,0091–0,0105, nah 0,0105–0,0125.
- **Rest:** Abweichungen von höchstens 4 % zu „nur C“.
- **Treppe und Plattform** (10 Punkte, auch Kanten): Abweichung ≤ 0,4 %.

Verworfene Testabstände:
- **Beginn der Eltern-Strecke (7 m) und Lumens 2·Zellradius:** Im Flur kommen
  nur Richtungen mit langer freier Sicht durch, und die sind hell. Die
  Westwand wird nah um +35–42 % heller, der Fleck bleibt bei `lumen`
  (0,031).
- **r = 0:** Die Decke wird in der Nutzer-Ansicht um 28 % dunkler.

Nicht im Modell:
- Die gedrehte Rampe; das Kastenmodell kennt nur achsparallele Kästen.
- Rauschen der echten Bin-Tiefen.
- GPU-Kosten: geschätzt 4 Atomics je Strahl für die Tiefe, dazu die
  Schwerpunkt-Summen (im Debug-Versuch +1 ms).

### GPU-Versuch 3: Option C + Lumens Tiefentest (10.12.) [M]

Erzeugt mit `mk_lumen.py` (Scratchpad) aus den gesicherten Originalen. Nur im
eigenen Debug-Editor; Shader und C++ im Repo direkt nach dem Start
zurückgesetzt.

Bausteine:
- **Option C:** `RC_LENGTH` 3,4641.
- **RC_COUNT:** je Sonde und Kaskade Summen der Ursprünge (relativ zur
  Zellecke) und der Normalen.
- **RC_TRACE:** Jeder Strahl schreibt seine Tiefe in die Bins der Kaskaden 0–2,
  ob er dort endet oder nicht (1 Wort je Bin: Summe in cm << 8 | Anzahl).
- **RC_ACCUMULATE:** mittelt die Tiefe über die Bilder wie das Licht (Halbwerte
  im State).
- **RC_MERGE:** Lumens Test.
  - Testpunkt X = Eltern-Schwerpunkt + ½·√3·Eltern-Zellgröße·d.
  - Der Elternteil zählt, wenn die Tiefe der Kind-Sonde in Richtung X die
    Strecke bis X erreicht.
  - Ohne Tiefe in dieser Richtung entscheidet die Seite der mittleren Normale.
  - Sieht eine Richtung keinen Elternteil, werden alle gemischt.
- **Speicher:** State +1 Wort je Bin (+14 MB je Puffer), Bins +1 Wort je Bin
  + 8 je Sonde.

Selbst geprüft:

| Prüfung | Original | Versuch 3 |
|---|---|---|
| Fleck x −4,5 fern / nah / fern nach Umweg | 0,032 / 0,011 / 0,083 | **0,0105 / 0,0115 / 0,0094** |
| Wand x −4,5 / −5,5, Nutzer-Ansicht 1 | 0,088 / 0,142 | **0,014 / 0,012** |
| Bildpunkte dort (0–255) | 117 / 133 | **37 / 35** |
| Wand x −5,5, Nutzer-Ansicht 2 | 0,14 | 0,0086 |
| Südwand am Durchgang, Stufe 1 (Bezug 0,012–0,015) | 0,0155 | 0,0159 |
| Südwand x −7,5 | 0,0085 | 0,0084 |
| Rampe, Treppe, Plattformen, Raumansicht | – | gleich, keine Flecken |
| `Room 0` (2 Ansichten), `car` | – | gleich |
| Bildunruhe beim Gehen (`Room 0` / `car` / `Room 2`) | 0,1–0,9 / 3,6 / 3,0–8,3 | 0,1–0,9 / 3,3 / 3,3–7,7 |
| RC-GPU-Zeit Debug `Room 2` / `Room 0` / `car` | 2,15 / 2,09 / 2,72 ms | 3,2–3,65 / 4,17 / 4,28 ms |

Bilder im Scratchpad: `lumen_crop.png`, `lumen_vs_orig1.png`,
`lumen_vs_orig3.png`.

Offen:
- **Kosten:** +1,1 bis +2,1 ms im Debug-Build, vor allem der Teil `Probes`
  (Summen-Atomics in RC_COUNT). Abnahme A9 (≤ +0,3 ms) im Debug verfehlt,
  Release nicht gemessen.
- **Ungeprüft:** Vulkan; Play mit bewegten Figuren.

**Sichtprüfung des Nutzers 10.12.:** „Sieht gut aus.“ Versuch 3 abgenommen (Nutzer hat in der Szene das IBL gesenkt). Offen bleiben die Kosten, Vulkan und der saubere Einbau.

### Einbau (10.12.) [M]

Im Arbeitsbaum, nicht committet: `shaders/radiance_cascades.hlsl`,
`addons/radiance_cascades/RadianceCascadesFeature.cpp/.hpp`.

Gegenüber Versuch 3 geändert:
- **Summen der Ursprünge und Normalen:** RC_COUNT schreibt nur noch in Kaskade 0.
  Der neue Kernel RC_GATHER (je Sonde der Kaskaden 1–3) summiert die 8 Kinder
  ganzzahlig und exakt nach oben.
- **Probes-Teil:** 1,1–1,8 ms → 0,4–1,15 ms.

Selbst geprüft:
- **DX11 Debug:**
  - 12 Ansichten ohne neue Flecken.
  - Bildpunkte der Wand in Nutzer-Ansicht 1 (x −1,5 … −7,5):
    - Original: 42 / 32 / 55 / 117 / 133 / 104 / 61
    - Versuch 3: 35 / 24 / 31 / 37 / 35 / 33 / 26
    - Einbau: 34 / 22 / 29 / 36 / 36 / 32 / 24
  - Ruhebild stabil (16,8–17,0).
- **Vulkan Debug:**
  - Bilder und Werte stimmig, keine Fehler im Log.
  - Stabil über 60 s und Kamerawechsel (16,2–16,4).
- **RC-GPU-Zeit:**

  | Szene | Debug | Release |
  |---|---|---|
  | `Room 2` | 2,5–3,1 ms | 2,9 ms |
  | `Room 0` | 3,35 ms | 2,8 ms |
  | `car` | 3,9 ms | 3,4 ms |

  Original Debug: 2,1 / 2,1 / 2,7 ms. Die DX11-Teilzeiten schwanken
  (zufällige Wartezeit). Ein Release-Vergleich mit dem Original fehlt.
- Release-Editor (DX11 + Vulkan) neu gebaut, passend zum neuen Shader.
