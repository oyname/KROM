# Plan – Lichtleck durch Wände in den Split Radiance Cascades

10. Dezember 2026. **Nur Plan.** Nichts davon ist gebaut; gebaut wird erst nach
Freigabe durch den Nutzer.

Vor der Arbeit lesen: `doc/POSTMORTEM_GI_WEISSE_WAND.md` und
`doc/POSTMORTEM_GI_FLIMMERN.md`. Deren Lehren gelten hier ausdrücklich:
Fall des Nutzers nachstellen, Abnahme vorher festlegen, die Messung selbst
prüfen, bei einem Zielkonflikt anhalten, keine eigenen GI-Verfahren, kein
Feintuning an Reglern.

## 1. Fehlerbild und Ursache (gemessen)

**Was der Nutzer sieht:** In `Room 2` ist die Flurseite der Wand
`Wand Nord Links` (Wand z −10,5 … −10,0, Fleck etwa x −3 … −6) zu hell. Beim
Näherkommen verschwindet der Fleck, beim seitlichen Gehen ändert er sich.

**Ursache:** `RC_MERGE` in `shaders/radiance_cascades.hlsl` (Zeilen 510–564)
mischt für jede Richtung einer Sonde der Kaskade c die 8 Eltern-Sonden der
Kaskade c+1 rein trilinear, **ohne Sichtprüfung**. Eine Sonde ist im Split RC
kein Punkt, sondern eine Zelle: Ihre Strahlen starten an allen sichtbaren
Halbpixeln in ihrer Zelle (`RC_TRACE`, `RcCoord`, `RC_SHIFT`). Eine
Eltern-Zelle kann deshalb vollständig auf der anderen Seite einer Wand liegen.

Ab Entfernungsstufe 2 (Kamera ≥ ca. 14 m nach `RcMeasure`) sind die Zellen der
Kaskade 1 2 m groß. Für die Sonden der Kaskade 0 an der Flurseite der Wand
gehen 25 % des Merge-Gewichts an Eltern mit z −9,83 … −7,83, also **hinter
der Wand** im offenen, vom Himmel beleuchteten Raum. Deren Strahlen starten
auf `Plattform West` (durch die Tür gesehen) und sehen über die Wand den
Himmel.

**Beleg:** Offline-Nachrechnung des Merge aus GPU-Rohdaten (MCP
`rc_probe_debug` mit `dumpDir`) stimmt exakt mit dem Shader überein. Punkt
(−4,5; 1,5; −10,5), Normale (0, 0, −1), Bestrahlungsstärke (Luminanz):

| Fall | Kamera | heute | ohne Eltern hinter der Wand |
|---|---|---|---|
| IBL | (9,957; 1,735; −15,56), Stufe 2 | 0,031 | 0,017 |
| IBL, zweiter stabiler Zustand (Hysterese je Kameraweg) | (9,957; 1,73; −14,5) | 0,098 | 0,019 |
| Sonne | (9,957; 1,73; −15,56) | 0,0091 | 0,0005 |
| IBL, nah (Stufe 1, Zellen 1 m) | – | 0,011 | (kein Leck über c0→c1) |

Eine echte, aber schwächere Aufhellung gibt es dort trotzdem: Die Steinwand
gegenüber hat eine Lücke (x −6,08 … −5,31). Exakte Himmelssicht per
Box-Raycast (`truth.py`): 0,0098 bei x −4,5 gegen 0,0028 bei x −2,5.

**Zweiter Kandidat derselben Art:** `RcIrradiance` (Ausgabe, Zeilen 624–651)
mischt die 8 Sonden der Kaskade 0 um den Pixel ebenfalls trilinear (gewichtet
mit `known²`), ohne Sichtprüfung. Ob er hier beiträgt, ist **nicht gemessen**
(siehe Schritt 0).

**Bekannte Grenze, nicht Teil dieses Plans:** Eine Zelle, die eine dünne Wand
enthält (z. B. c1-Zelle z −11,83 … −9,83 mit beiden Wandseiten), mischt
Strahlen beider Seiten schon beim Sammeln in denselben Bins. Das löst keine der
Optionen unten. Laut Nachrechnung ist dieser Anteil im gemessenen Fall klein
(ohne die Eltern hinter der Wand bleiben 0,017–0,019).

### Nachtrag 10.12.: Der Fleck hat zwei Teile

Nachrechnung der ganzen Kette (c3 → c0, `chain.py`, stimmt auf 0,1 % mit dem
Shader) und exakte Sonnen-Referenz (ein Lichtsprung, Box-Modell,
`truth_sun.py`). Sonnenfall, Wandpunkte y 1,5, Normale (0, 0, −1):

| x | Referenz (relativ) | Kamera nah (5; −15,56) | Kamera fern (9,957; −15,56) | fern ohne Eltern hinter der Wand |
|---|---|---|---|---|
| −1,5 | 0,050 | 0,042 | 0,0009 | 0,0010 |
| −2,5 | 0,023 | 0,026 | 0,0014 | 0,0009 |
| −3,5 | 0,0095 | 0,015 | 0,0048 | 0,0008 |
| −4,5 | 0,0043 | 0,0080 | 0,0091 | 0,0005 |
| −5,5 | 0,0025 | 0,0043 | 0,0082 | 0,0004 |
| −6,5 | 0,0015 | 0,0027 | 0,0030 | 0,0002 |

- **Kamera nah:** folgt der Referenz (heller zur Tür hin, wo die Sonne auf
  `Steine Boden Aussen` fällt). Das ist das richtige Bild.
- **Kamera fern, Teil 1 (Leck):** Ab x ≈ −4 liegen die Punkte in Stufe 2;
  dort entsteht der Buckel bei x −4,5 … −5,5 aus den Eltern hinter der Wand.
- **Kamera fern, Teil 2 (fehlendes echtes Licht):** Zur Tür hin ist die Wand
  20- bis 45-mal zu dunkel, auch noch in Stufe 1 (x −2,5). Dieselbe Sonde,
  dieselben Richtungen zum Sonnenfleck an der Tür: Strahlen und
  Durchgangsanteil fast gleich, aber das Licht am Treffer 0,0004 statt 0,030
  (c1) und 0,0021 statt 0,039 (c2). Das Licht des Treffers kommt aus dem
  Surface Cache (`RcDirectLight`, `gCellAccum`).
  **Korrektur nach Messung im eigenen Editor (10.12. abends):** Teil 2 hängt
  vom Kameraweg ab, nicht vom Abstand. War die Kamera vorher nah, ist die Wand
  auch von fern richtig hell (0,071 an der Tür). Nach Leeren des Cache an
  Kamera-x 5 … 9 wird sie in 8 s hell (0,064–0,079); damit ist der Verdacht
  „Zellstufe `ScLevel`“ widerlegt. Dunkel war sie nur direkt nach dem Start
  bei Kamera-x 9,957 (0,0073) und nach Leeren des Cache dort (80 s schwarz);
  das ist ungeklärt. Den Fleck selbst zeigte der frische Start fern nicht
  (x −4,5: 0,00074).

Folge für den Plan: Behebt man nur das Leck, wird die Wand aus der Ferne auf
der ganzen Strecke fast schwarz und beim Nähern zur Tür hin hell. Der
Nah/Fern-Unterschied bliebe. Teil 2 muss vor einem Bau geklärt sein.

## 2. Wie Lumen (UE 5.3) das löst

Quellen lokal unter
`E:/Program Files/Epic Games/UE_5.3/Engine/Shaders/Private/Lumen/`.

1. **Mindest-Strahlweg vor der Interpolation**
   (`LumenRadianceCacheInterpolation.ush`, `GetRadianceCacheCoverage`,
   Z. 188–203): Ein Screen-Probe-Strahl muss erst
   `MinTraceDistanceBeforeInterpolation = ProbeTMin + Zellgröße·√3` selbst
   zurücklegen, bevor er Licht aus dem Radiance Cache liest
   (`LumenScreenProbeTracing.usf` Z. 139/693). Der Cache selbst wird dann
   **ohne** Sichtprüfung trilinear gelesen (`SampleRadianceCacheInterpolated`,
   nur Kugel-Parallaxe). Lumen verhindert das Leck also dadurch, dass der
   Nahbereich bis über die Zelldiagonale hinaus mit echten Strahlen abgedeckt
   ist.
2. **Verdeckungstest beim Mischen mit Nachbar-Sonden**
   (`LumenRadianceCache.usf`, Raumfilter der Sonden, Z. 958–1001): Vor dem
   Mischen der Radiance einer Nachbar-Sonde in derselben Richtung prüft Lumen
   mit der **Trefferentfernung der eigenen Sonde** (`DepthProbeAtlasTexture`),
   ob ein Punkt auf dem Strahlweg der Nachbarin
   (`Nachbarposition + 2·OcclusionDistance·Richtung`) von der eigenen Sonde aus
   sichtbar ist. Wenn nicht: Gewicht 0, Kommentar „to reduce leaking“.
   Strukturell ist das genau unser Merge: Licht einer Richtung aus anderen
   Sonden übernehmen.
3. **Sondenverdeckung beim Interpolieren der Irradiance**
   (`SampleIrradianceCacheInterpolated`, Z. 395–445, `PROBE_OCCLUSION_INTERPOLATION`):
   Mittelwert und Quadratmittel der Trefferentfernung je Richtung
   (Chebyshev-Test wie DDGI) senken das Gewicht von Sonden hinter Wänden.
   Genutzt im Irradiance-Field-Gather (`r.Lumen.IrradianceFieldGather`).
4. **Ebenen-/Tiefengewicht der Screen Probes**
   (`LumenScreenProbeGather.usf`, `CalculateUpsampleInterpolationWeights`,
   Z. 145–175): Probes, die nicht in der Ebene des Pixels liegen, bekommen
   `exp2(-10000·(Ebenenabstand/Tiefe)²)`. Bei uns entspricht das der Ausgabe
   `RcIrradiance`.

Lumen hat **keine** Entsprechung zu Zellen-Sonden mit vielen Startpunkten; die
Übertragung braucht deshalb je Sonde einen Bezugspunkt (siehe Option A).

## 3. Optionen

Alle drei sind allgemein (keine Szenen- oder Objekt-Sonderfälle).

### Option A – Lumens Verdeckungstest im Merge (zur weiteren Prüfung empfohlen)

Übertragung von Lumen-Stelle 2 auf `RC_MERGE`:

- **Bezugspunkt je Sonde:** Schwerpunkt der Startpunkte ihrer Strahlen (Summe
  der Positionen + Anzahl, je Kaskade und Entfernungsstufe, Festkomma per
  Atomics in `RC_COUNT` bzw. einem eigenen Zähldurchgang). Der Zellmittelpunkt
  taugt nicht, er liegt oft in der Wand.
- **Trefferentfernung je Sonde, grob:** für die Kaskaden 0–2 (die Kinder)
  je Sonde 8 × 4 = 32 Richtungen, Mittel von `min(t, Obergrenze)` aller
  Strahlen der Sonde in dieser Richtung, mit derselben Verlaufsgewichtung wie
  die Bins (`RC_ACCUMULATE`). Richtungen ohne Strahl (in die Fläche hinein)
  gelten als Entfernung 0. Das entspricht Lumens `DepthProbeAtlasTexture`,
  nur gröber (wie Lumens `OcclusionProbeResolution`).
- **Test im Merge:** Für jede der 8 Eltern-Sonden Prüfpunkt
  `X = Schwerpunkt_Eltern + Start_des_Eltern-Intervalls · Richtung`; ist die
  Trefferentfernung des Kindes in Richtung `X − Schwerpunkt_Kind` kleiner als
  `|X − Schwerpunkt_Kind|`, Gewicht 0. Die übrigen Eltern werden wie heute
  über `sum.a` neu normiert; fallen alle weg, greift der vorhandene Zweig
  „nothing known beyond“.
- **Ausdrückliche Abweichung von Lumen:** Lumen setzt den Prüfpunkt bei
  `2·max(TMin, √3·Zellgröße)`. Bei 2-m-Zellen wären das ~7 m; in kleinen
  Räumen würden fast alle Eltern verworfen. Der Prüfpunkt am Beginn des
  Eltern-Intervalls (`RcEnd(c)`) ist die RC-Entsprechung: Ab dort beginnt das
  Licht, das die Eltern-Sonde in dieser Richtung liefert. Das ist vor dem Bau
  mit dem Nutzer abzustimmen.
- Wirkt auch für Böden und Decken vor der Wand (Kind auf dem Flurboden,
  Eltern hinter der Wand: der Strahl zum Prüfpunkt trifft die Wand). Eine reine
  Ebenen-Prüfung (Option B) erkennt diesen Fall nicht.

**Kosten (Schätzung):** GPU +0,1 … 0,3 ms (Zähl-Atomics je Halbpixel, ein
zusätzlicher Wert je Strahl, im Merge 8 Lesezugriffe mehr je Richtung).
Speicher: Entfernungen (4096+2048+512)·32 Worte ≈ 0,85 MB je Puffer, mit
Verlauf und 2 Ansichten < 5 MB; Schwerpunkte 6784 · 4 Worte, vernachlässigbar.
Code: Shader `RC_COUNT`/`RC_TRACE`/`RC_ACCUMULATE`/`RC_MERGE`, Puffergrößen in
`RadianceCascadesFeature.cpp`, `rc_probe_debug` um Schwerpunkt und
Verdeckung je Eltern-Sonde erweitern. Etwa 1–2 Tage inkl. Messung.

**Keine bewährte Lösung:** Lumens Sonden sind Punkte; unsere haben viele
Strahlursprünge in einer Zelle. Ein einzelner Schwerpunkt und grobe
Entfernungen stehen nur ungefähr für diese Ursprünge. Sie können gültiges
Licht verwerfen oder neues Flimmern erzeugen, etwa wenn der Schwerpunkt
zwischen zwei Flächen liegt oder von Bild zu Bild wandert. Dazu kommt die
ausdrückliche Abweichung beim Prüfpunkt. Ob A trägt, zeigt erst die Messung.

**Risiken:** Abdunklung an Innenecken (Eltern-Schwerpunkt liegt auf einer
Fläche, der Prüfstrahl streift sie) und an dünnen Objekten; Flackern, wenn die
grobe Entfernungstabelle zu wenig Strahlen je Richtung hat (darum mit Verlauf);
Verwerfen ändert das Bild auch dort, wo das bisherige Mischen „zufällig
richtig“ war. Die Grenze aus Abschnitt 1 (Zellen mit beiden Wandseiten) bleibt.

### Option B – Ebenentest nach Lumens Screen-Probe-Gewicht (billig, unvollständig)

Je Sonde Schwerpunkt und mittlere Normale der Startpunkte. Eltern, deren
Schwerpunkt mehr als eine Toleranz **hinter** der Ebene des Kindes liegt,
bekommen Gewicht 0 (bei kurzer mittlerer Normale, also gemischten Zellen,
kein Test). Gleiche Prüfung optional in `RcIrradiance`.

**Kosten:** GPU < 0,1 ms, Speicher vernachlässigbar, etwa 1 Tag.

**Grenzen:** Erkennt nur Eltern hinter der eigenen Fläche, nicht hinter einer
anderen (Flurboden vor der Wand leckt weiter). Lumen nutzt den Ebenenabstand
beidseitig für Pixel gegen Screen Probes; die einseitige Form ist eine eigene
Ableitung. Deshalb nur als Rückfall, falls Option A an Kosten oder Flackern
scheitert.

### Option C – Mindest-Strahlweg wie Lumen (`MinTraceDistanceBeforeInterpolation`)

`RC_LENGTH` so anheben, dass das Intervall der Kaskade 0 mindestens die
Diagonale einer Eltern-Zelle abdeckt: `RcEnd(0) ≥ 2·√3 ≈ 3,46`
Sondenabstände (heute 1,6). Die Strahlen laufen im Split RC ohnehin bis zum
Treffer; die Spurkosten ändern sich nicht.

**Kosten:** eine Konstante, GPU ±0.

**Warum nicht empfohlen:** Senkt nur den Anteil der Strahlen, die an die
Eltern übergeben werden; wer weiter als 3,5 Abstände frei läuft (entlang des
Flurs), holt weiter Licht von Eltern hinter der Wand. Ändert die
Intervallaufteilung des Papers und damit das Bild überall (weniger
Richtungsauflösung im mittleren Bereich, weichere Schatten). Der Effekt lässt
sich aus den vorhandenen Dumps nicht nachrechnen, weil die Bins nach
Entfernung schon einsortiert sind.

### Empfehlung

**Option A zur weiteren Prüfung, ohne sie umzusetzen.** Sie überträgt die
Lumen-Stelle, die genau unser Problem behandelt (Licht anderer Sonden in einer
Richtung übernehmen), und erfasst auch Verdecker, die nicht in der Ebene der
Sonde liegen. Bewährt ist sie für Zellen-Sonden aber nicht (siehe „Keine
bewährte Lösung“ oben).

Reihenfolge: **zuerst die Ausgabe prüfen** (Schritt 0), **dann A bewerten**,
unter anderem mit der Offline-Vorschau (Schritt 2). Über einen Bau entscheidet
der Nutzer erst danach. Option B bleibt Rückfall, Option C wird nicht gebaut.
Zellen mit beiden Wandseiten bleiben eine bekannte Grenze (Abschnitt 1).

### Bewertung 10.12. (Schritt 0 und Offline-Vorschau von A)

Nachgestellt mit den gespeicherten Werten des Nutzers (Sonne 5 waagerecht,
IBL 0,5, seine Kamera (9,957; 1,735; −15,56)) im eigenen Debug-Editor. Der
Fleck erscheint nur, wenn die Wandstelle in Stufe 2 liegt: bei der
Kamerabewegung des Nutzers 0,09–0,15 mit Stufe-2-Anteil, 0,01–0,03 ohne.

**Schritt 0:** Die Ausgabe (`RcIrradiance`) liest an der Fleckstelle nur die
Sonden der Wandzelle selbst; Sonden hinter der Wand kommen dort nicht vor. Das
Leck läuft ganz über den Merge: 0,127 → 0,020 ohne Eltern hinter der Wand.

**Offline-Vorschau von A** (`sim_a.py`): sichtbare Flächen aus der Kamera im
Box-Modell (169 von 172 Sonden der Kaskade 0 stimmen mit der GPU überein),
daraus Schwerpunkte und Trefferentfernungen je Sonde, Test im nachgerechneten
Merge. Vergleich mit der Nahansicht (Kamera x 2,5, Stufe 0/1) als Referenz:

| Punkt | nah (Referenz) | fern heute | A wie geplant (Mittel) | exakter Sichttest vom Schwerpunkt | Variante „weitester Strahl“ [A] |
|---|---|---|---|---|---|
| Fleck x −4,5 | 0,0100 | 0,127 | 0,0027 | 0,103 | 0,021 |
| Wand x −5,5 | 0,0105 | 0,118 | 0,0024 | 0,095 | 0,022 |
| Wand x −5,8, y 0,8 | 0,0106 | 0,102 | 0,0022 | 0,087 | 0,022 |
| Flurboden (−3,5; −13,8) | 0,0204 | 0,0185 | 0,0053 | 0,0099 | 0,0181 |
| Decke (−5,5; −14,0) | 0,0123 | 0,0088 | 0,0039 | 0,0046 | 0,0088 |
| Südwand (−6,2; −16,4) | 0,0150 | 0,0145 | 0,0060 | 0,0129 | 0,0145 |
| Westwand (−9,1; 1,7; −11,1) | 0,0048 | 0,0081 | 0,0032 | 0,0045 | 0,0070 |

(Vollständige Liste mit 18 Punkten: Ausgabe von `sim_a.py` und `near_ref.py`.)

- **A wie geplant scheidet aus:** überall 2- bis 10-mal zu dunkel, auch ohne
  Leck. Das Mittel der Entfernungen über viele Ursprünge ist zu kurz.
- **Berichtigt (abends):** Die folgende Aussage war ein Simulationsfehler (Prüfstrahl startete auf der Wandfläche); richtig gerechnet schließt ein Sichttest das Leck, siehe [RECHERCHE_RC_LECK.md](RECHERCHE_RC_LECK.md). Alte Aussage: **Auch ein exakter Sichttest vom Schwerpunkt hilft nicht:** Der Prüfpunkt
  am Beginn des Eltern-Intervalls liegt bei Eltern hinter der Wand in genau den
  Richtungen, auf die es ankommt, wieder auf der Flurseite; der Fleck bleibt
  (0,103). Schwerpunkte gemischter Zellen tragen den Test nicht.
- **Variante „weitester Strahl“** (je Richtung der weiteste Treffer statt des
  Mittels): Fleck 0,127 → 0,021 (= ohne Eltern hinter der Wand), andere Stellen
  höchstens 15–20 % dunkler. Das ist eine eigene Ableitung ohne Lumen-Vorlage
  **[A]**, auf der GPU mit Verlauf schwer stabil zu halten, und bleibt beim
  Fleck doppelt so hell wie nah.
- **Nebenbefund:** Auch ohne Leck sind viele Stellen aus der Ferne 1,5- bis
  2-mal heller als nah (Flurboden, Westwand). Ursache nicht untersucht.

**Folge:** Option A ist in der geplanten Form widerlegt. Nach Lehre 4 der
Post-Mortems hier anhalten. Offen als nächster Messschritt (nur nach Freigabe):
Option C (Lumens `MinTraceDistanceBeforeInterpolation`) als Ein-Konstanten-
Versuch im eigenen Debug-Editor; sie lässt sich aus Dumps nicht nachrechnen.

### Versuch Option C, 10.12. abends

`RC_LENGTH` 1,60 → 3,4641 (2·√3 = Diagonale einer Eltern-Zelle in
Sondenabständen, Lumens `MinTraceDistanceBeforeInterpolation` mit TMin 0), nur
im eigenen Debug-Editor (DX11), danach zurückgesetzt. Fester Weg nach
Neustart: fern (Kamera des Nutzers) → nah (x 2,5) → wieder fern; Szene mit den
gespeicherten Werten des Nutzers. `run_path.py`.

| Punkt | heute fern frisch | heute fern nach Umweg | heute nah | C fern frisch | C fern nach Umweg | C nah |
|---|---|---|---|---|---|---|
| Fleck x −4,5 | 0,032 | 0,083 | 0,011 | 0,012 | 0,016 | 0,010 |
| Wand x −5,5 | 0,032 | 0,079 | 0,011 | 0,012 | 0,014 | 0,012 |
| Wand x −5,8 y 0,8 | 0,034 | 0,071 | 0,010 | 0,018 | 0,017 | 0,011 |
| Wand x −1,5 | 0,0027 | 0,0073 | 0,0094 | 0,0024 | 0,0071 | 0,0086 |
| Flurboden | 0,022 | 0,025 | 0,022 | 0,017 | 0,021 | 0,023 |
| Decke | 0,0049 | 0,0065 | 0,0126 | 0,0066 | 0,0082 | 0,0114 |
| Südwand | 0,0068 | 0,013 | 0,016 | 0,0036 | 0,010 | 0,018 |
| Westwand | 0,0031 | 0,0059 | 0,0050 | 0,0015 | 0,0031 | 0,0062 |

- Fleck: 0,083 → 0,016 (A2 erfüllt), fern/nah 1,2–1,6 (A5 knapp erfüllt).
- Hysterese am Fleck 0,012 gegen 0,016 = 33 % (A4 mit ≤ 15 % nicht erfüllt,
  vorher 160 %).
- Nahbild praktisch unverändert (−10 … +25 %). Fern frisch werden Südwand und
  Westwand dunkler (0,0068 → 0,0036, 0,0031 → 0,0015); diese Stellen sind aber
  schon heute je nach Kameraweg um den Faktor 2 verschieden.
- GPU-Zeit unverändert (Bild 13,99 → 13,86 ms, Debug-Build); die Strahlen laufen
  ohnehin bis zum Treffer.
- Nicht geprüft: `Room 0`, `car`, Flackern in Bewegung, Vulkan, Sichtprüfung
  des Nutzers. Bilder: `option_c_vergleich.png` im Scratchpad.

## 4. Abnahme (vor dem Bau festgelegt)

Messpunkt P = (−4,5; 1,5; −10,5), Normale (0, 0, −1), Szene `Room 2`,
Kameras aus der Diagnose (oben). Werte = `pixelIrradianceLum` von
`rc_probe_debug`.

| Nr. | Kriterium | Grenze |
|---|---|---|
| A1 | IBL-Fall fern | ≤ 0,021 (heute 0,031, Ziel 0,017) |
| A2 | heller Zustand (Kamera z −14,5) | ≤ 0,024 (heute 0,098, Ziel 0,019) |
| A3 | Sonnenfall | ≤ 0,001 (heute 0,0091, Ziel 0,0005) |
| A4 | Hysterese: dieselbe Kamera über beide bekannten Kamerawege | Unterschied ≤ 15 % |
| A5 | nah (Stufe 1) gegen fern (Stufe 2) am selben Punkt | Verhältnis 0,67 … 1,6; Fleck taucht beim Nähern nicht mehr auf/ab |
| A6 | Profil x = −1,5 … −8 in 0,5-m-Schritten (`sweep2.py`) | hellster Bereich bei der echten Lücke (x −4,5 … −6), keine Sprünge an Eltern-Zellgrenzen |
| A7 | keine Abdunklung anderswo: feste Kontrollpunkte in `Room 2` (Plattform, offene Raumseite, dunkle Ecke x −9, z −10,5), `Room 0`, `car` | Änderung ≤ 5 % (Ecke ≤ 10 %), mittlere GI-Luminanz fester Ansichten ≤ 3 % außer an Leckstellen |
| A8 | Flackern: Wandmessung wie im Post-Mortem (Drehen 0,8°/2,2° je Bild, Würfel fährt), Play-Modus | nicht mehr als 10 % schlechter |
| A9 | GPU-Zeit RC gesamt, GTX 1660, DX11 und Vulkan, `Room 2`/`Room 0`/`car` | + ≤ 0,3 ms |
| A10 | Speicher | + ≤ 5 MB |
| A11 | Sichtprüfung des Nutzers im Release-Editor: Flur entlanggehen, nähern, seitlich gehen | Fleck weg oder nur noch die schwache echte Aufhellung |

Gilt A1–A3 nur teilweise und kostet das Weitere Abdunklung in A7: **anhalten**
und dem Nutzer den Zielkonflikt vorlegen, kein Nachregeln.

## 5. Ablauf und Messverfahren

0. **Ausgabe prüfen (vor jedem Bau, nur Messung):** Mit `rc_probe_debug`
   (liefert die 8 Ausgabe-Sonden mit Gewicht und Startort der Strahlen) für die
   drei Fälle klären, welchen Anteil `RcIrradiance` von Sonden hinter der Wand
   bekommt. Nachrechnung analog `whatif.py` (Sonden mit Startpunkten hinter der
   Wand weglassen). Ist der Anteil > 10 % des Restwerts, kommt der Test aus
   Option A (mit dem Pixel als Kind und seiner eigenen Sonde als
   Entfernungsquelle) oder der Ebenentest aus Option B auch in die Ausgabe –
   vorher mit dem Nutzer klären.
1. **Ausgangsstand sichern:** Alle Abnahmewerte A1–A9 mit dem heutigen Stand
   messen, je einmal wiederholen (Wiederholbarkeit) und einmal ohne GI
   (Plausibilität der Messung). Projektdateien direkt vor den Läufen sichern,
   nur Änderungen der Läufe zurückspielen.
2. **Offline-Vorschau:** `whatif.py` um den Test aus Option A erweitern und auf
   die vorhandenen Dumps anwenden, soweit die Dumps dafür reichen (Schwerpunkte
   lassen sich aus der Tiefe nicht nachträglich gewinnen; deshalb erst nach
   Schritt 3 vollständig). Ziel: der Shader-Wert muss mit der Nachrechnung auf
   1 % übereinstimmen, sonst ist die Messung falsch.
3. **Bau** (nur nach ausdrücklicher Freigabe, nach Schritt 0 bis 2): Schwerpunkte und grobe Entfernungen, dann Test im
   Merge; `rc_probe_debug` meldet je Eltern-Sonde „verworfen ja/nein“.
   Shaderversuche nur im eigenen Editor (LOCALAPPDATA umgelenkt, Port 47812,
   eigener `shaders/`-Ordner), nie in `<repo>/shaders` während der Nutzer den
   Release-Editor nutzt, nie im Release-`bin`. Builds nur mit `-j2`, nie
   parallel zu GPU-Messungen.
4. **Messen:** A1–A10 in derselben Reihenfolge wie in Schritt 1, DX11 und
   Vulkan, erst `Room 2` (schwerster Fall), dann `Room 0` und `car`.
5. **Nutzer schaut (A11)**, erst danach Commit/PR.

## 6. Risiken

- **Abdunklung** an Innenecken, unter Tischen, an dünnen Objekten (Eltern
  verworfen, obwohl sie Licht beitragen). Gegenmittel ist nur die Messung A7,
  kein Regler.
- **Neues Flackern** durch schwankende Entfernungstabelle bei wenigen Strahlen
  je Sonde (besonders Stufe 3, kleine Zellen am Bildrand). Mit Verlauf wie die
  Bins; A8 prüft es.
- **Andere Szenen:** `Room 0` (geschlossener Drachenraum, wird laut
  Post-Mortem schon heute unzuverlässig dunkel) und `car` (Eingang, offene
  Fläche) können sich sichtbar ändern; beide gehören in A7.
- **Restleck** in Zellen mit beiden Wandseiten (Abschnitt 1) bleibt; falls der
  Nutzer danach noch Lecks sieht, ist das ein eigener Plan (z. B. Sonden je
  Normalenrichtung wie die Surface-Cache-Zellen, `ScNormalBucket`).
- **Hysterese** kann eine zweite Ursache haben (Cache-Zelle der Raumseite
  vorhanden oder nicht). Erfüllt A4 nach dem Bau nicht, gesondert messen statt
  nachzubessern.

## Anhang – Werkzeuge der Diagnose

- **MCP `rc_probe_debug`** (`doc/MCP.md`; uncommittet in
  `addons/radiance_cascades/RadianceCascadesFeature.cpp/.hpp` und
  `app/KromEditorAppMcp.cpp`): `point`, `normal`, optional `dumpDir` für
  `state.bin`, `work.bin`, `merged.bin`, `irradiance.bin`, `meta.json`.
- **Skripte** (Kopie außerhalb des Repos unter
  `C:\Users\HO\AppData\Roaming\Claude\side-session-notes\local_e7229cec-c0ec-4443-8d67-9b260d38659f\rc_wandleck_skripte\`):
  - `ana.py` – liest die Dumps, bildet `RcTableIndex`, RGB9E5 und Halbfloats
    nach; listet für P die 8 Sonden der Kaskade 0 und deren Eltern der
    Kaskade 1 mit Zellgrenzen, Strahlen, Durchgangsanteil, eigenem und
    gemischtem Licht.
  - `whatif.py` – rechnet `RC_MERGE` der Kaskade 0 aus den Dumps exakt nach,
    optional ohne ausgewählte Eltern (`skip`); daraus stammen die Werte „ohne
    Eltern hinter der Wand“. Aufruf: `python whatif.py <dump> <x> <lod>`.
  - `truth.py` – exakte kosinusgewichtete Himmelssicht von Wandpunkten gegen die
    achsparallelen Boxen von `Room 2` (Referenz für A6).
  - `mcp.py`, `sweep2.py`, `rep.py` – MCP-Aufruf, Profil entlang der Wand,
    wiederholte Messung an einem Punkt (Hysterese/Schwankung).
