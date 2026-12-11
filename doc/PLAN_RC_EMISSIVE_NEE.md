# Plan: leuchtende Objekte gezielt anpeilen (Next Event Estimation) in den Radiance Cascades

Stand 2026-12-11, Branch `feature/rc-emissive-nee` (von `main`, fa3cf95). Nur Plan, nichts gebaut.
Abweichung von Lumen mit Freigabe des Nutzers („lass uns was neues erfinden“). Lumen hat für kleine,
helle Emissiv-Objekte nichts Wirksames.

## Anlass

Room 2, Wand gegenüber dem Emissiv-Block (`wuerfel`, 1 × 3 × 0,48 m, `Rot.mat` emissiv 1,5):
die Wand flimmert, aus der Ferne stärker. Gemessen 2026-12-11:

- **Strahlen je Sonde und Bild:**
  - nah an der Wand: ≥ 512
  - Startkamera: 64–255
  - hinterer Gang: 16–63
- **Auf den Block:** Er deckt etwa 1 % der Halbkugel ab. An der Startkamera treffen ihn also etwa 1–3 Strahlen
  pro Bild, über die 0,1 s Mittelung 3–15. Das ist Monte-Carlo-Rauschen eines kleinen, hellen Ziels.
- **Bisherige Versuche:**
  - Importance Sampling: −35 bis −45 %, nicht sichtbar.
  - Ruhiger Fernanteil (Schritt 0 Radiance Cache): etwa halbiert, Wand bleibt unruhig.

## Verfahren

Bewährt aus der Pfadverfolgung (Next Event Estimation, Veach 1997), neu übertragen auf die Sonden der
Kaskade 0:

1. **Emitterliste** (neuer Pass RC_EMITTERS, einmal pro Bild, alle Instanzen):
   - Aufgenommen werden Instanzen, deren Material leuchtet: `gMaterials[id*2+1]` (mittlere Emission je Material,
     vom Surface Cache gefüllt), Luminanz > ε.
   - Je Emitter wird gespeichert: Instanz, Emission, Weltquader aus der Wurzel des BLAS (`gBlasNodes[blasNodeOffset]`)
     mit `objectToWorld`.
   - Höchstens 64 Emitter, die hellsten (Emission × Fläche). Der Rest bleibt wie heute bei den Zufallsstrahlen.
   - Zusätzlich eine Markierung je Instanz: „ist in der Liste“.
2. **Zufallsstrahlen ohne Listen-Emission:** In `RcHitRadiance` zählt die Eigenleuchtkraft einer Instanz aus der
   Liste nicht mehr. Ihr gestreutes Licht (Albedo · Zelle) zählt weiter. So zählt nichts doppelt.
   - Erste Stufe ohne MIS: Die Emission kommt nur über das Anpeilen.
   - MIS nur, falls nahe große Emitter Rauschen zeigen.
3. **Anpeilen je Sonde** (neuer Pass RC_EMISSIVE, eine Gruppe je Sonde der Kaskade 0, K Proben, anfangs K = 16):
   - Ursprung: der mittlere Strahlursprung der Sonde aus den Summen (`RcProbeSums`), wie bei RC_MERGE.
   - Emitter wählen mit Wahrscheinlichkeit ∝ Emission × Raumwinkel seiner Hüllkugel.
   - Richtung: gleichverteilt im Kegel der Hüllkugel, pdf = 1/(2π(1−cos θmax)). Später besser: Punkt auf der
     Quaderoberfläche, das passt bei Blöcken fast immer.
   - Schattenstrahl `TraceClosest`. Trifft er die gewählte Instanz, gilt L = Emission des Treffers, sonst 0.
   - Beitrag zu jeder der 64 Normalen des Irradiance-Oktaeders: L · max(0, n·d) / (pdf · P(Emitter)) / K.
   - Erwartungstreu: Der Kegel enthält die ganze Fläche des Emitters, außerhalb des Meshes ist der Beitrag 0.
4. **Zeitlich mitteln** wie die Bins: im State je Ansicht, 64 Normalen × (RGB9E5 + Gewicht), dieselbe Abklingzeit
   0,1 s. Die alte Sonde wird über die Tabelle des letzten Bildes gefunden, wie in RC_ACCUMULATE.
5. **Zusammenführen** in RC_IRRADIANCE: `gIrr = Irradiance der Bins (ohne Listen-Emission) + Irradiance des Anpeilens`.
   Der Anteil „bekannt“ bleibt der der Bins.

Erwartung für die Wand:
- Heute trifft etwa 1 von 100 Strahlen den Block, relative Streuung des Block-Anteils ≈ 100 % pro Bild.
- Mit Kegel und K = 16, Trefferquote ≈ 40 %: ≈ 30 % pro Bild, also etwa ⅓.
- Mit Quader-Oberfläche (Treffer ≈ 100 %): nahe 0, übrig bleibt nur Sichtbarkeit am Rand.

## Schritt 0: vorher abschätzen (vor dem Bau)

Diagnose, kein Einbau:
- In `RcHitRadiance` wird die Eigenleuchtkraft aller leuchtenden Instanzen auf 0 gesetzt.
- Das zeigt die Untergrenze: so ruhig wird die Wand, wenn das Licht des Blocks gar kein Zufallsrauschen mehr hat.
  Das Anpeilen fügt nur wenig Rauschen hinzu.
- Messung: `ab.py` an der Startkamera und den Flurperspektiven, Vulkan, Belichtung EV 3 fest, Original zweimal.

Bewertung:
- Die Wand wird dabei dunkler. Ich bewerte deshalb auch die Streuung relativ zur Helligkeit.
- Erreicht die Untergrenze an der Wand ≤ ¼ der heutigen Streuung: bauen.
- Sonst flimmert die Wand auch ohne Block-Licht. Dann hilft das Anpeilen nicht: anhalten und berichten.

## Kosten (Schätzung)
- 4096 Sonden × 16 Schattenstrahlen ≈ 65 000 Strahlen. Heute sind es etwa 225 000 Pixelstrahlen (Rays ≈ 0,8 ms Release).
  Schätzung +0,2 bis 0,4 ms.
- Emitterliste vernachlässigbar.
- Speicher: 64 × 2 Wörter × 4096 Sonden ≈ 2 MB pro State, also 4 MB pro Ansicht.
  - Speichertestgrenze für 2 Ansichten (250 MB, heute 244) würde reißen: Test anheben oder auf 16 Normalen
    gehen. Das entscheide ich nach Messung und nenne es.

## Risiken
- **Emitter dicht an der Sonde** (die Wand ist selbst leuchtend oder grenzt an den Block): Ohne MIS ist der
  Kegel dann groß und die Trefferquote klein. MIS als zweite Stufe.
- **Ursprung = Mittelpunkt der Sonde:** In Ecken kann der Schattenstrahl anders verdeckt sein als für einzelne
  Pixel. Das ist dieselbe Näherung wie bei RC_MERGE. Prüfen an Ecken nahe dem Block.
- **Mittlere Emission je Material:** Bei Emissiv-Texturen mit Mustern stimmt der Mittelwert, die Muster
  verwischen. Das ist richtig für Fernlicht, falsch für direkt daneben.
- **Bewegte Emitter:** Die Liste wird jedes Bild neu gebaut, das Licht folgt in 0,1 s wie heute.
- **Viele Emitter** (> 64): Der Rest bleibt verrauscht wie heute.

## Abnahme
1. Wand Startkamera: stärkste Stelle und oberste 10 % ≤ ¼ des heutigen Werts (Vulkan und DX11, EV 3 fest,
   Original zweimal als Rauschmaß).
2. Helligkeit im Mittel innerhalb des Rauschens Original/Original. Das Anpeilen muss dasselbe Licht liefern.
3. Keine neuen Fehler: Room 2 (Flur, Ecken am Block, Rampe, Treppe, Raum), Room 0, car.
4. Bewegung: `lag.py` und verschobener Emissiv-Block nicht schlechter.
5. Kosten Release Vulkan/DX11. FXC-Log prüfen (RC muss auf DX11 laufen).
6. Erst danach sieht der Nutzer es an. Commit/PR nur nach Freigabe.

## Ablauf
1. Schritt 0. Ergebnis berichten, dann Freigabe für den Bau.
2. Bau: Emitterliste → Zufallsstrahlen ohne Listen-Emission → Anpeilen → Mitteln → RC_IRRADIANCE.
3. Kontrolltest:
   - Nur-Anpeilen-Ansicht: Block-Licht allein.
   - Vergleich mit einem Lauf mit sehr vielen Zufallsstrahlen über lange Zeit; Mittelwert gleich?
4. Messen nach Abnahme. Bei Zielverfehlung anhalten, kein Feintuning.
5. Nutzer schaut, danach PR (englisch).

## Ergebnisse Stufe 1 und 2 (2026-12-11, Vulkan, EV 3 fest, Original zweimal)

| Ansicht | stärkste Stelle Original → Stufe 1 (Anpeilen je Sonde) → Stufe 2 (+ MIS, Ursprung = Pixel nächst Zellmitte) |
|---|---|
| Startkamera | 5,5–7,6 → 2,7 → 2,5 |
| user1 | 6,1–6,6 → 2,8 → 2,6 |
| user2 | 5,3–5,9 → 2,4 → 2,0 |
| nah am Block | 1,8 → 5,0 → 2,8 (schlechter als Original) |
| west | 1,6–2,2 → 4,8 → 2,7 (schlechter als Original) |

- Stufe 2: Die Wand flimmert deutlich weniger, aber es entstehen **stehende Flecken ±9/255**.
  Ein einziger Ursprung je Sonde sieht den Block durch die Lücke anders als die Pixel daneben.
- Nah am Block reichen 16 Proben je Sonde nicht: Der Block erscheint groß, und das Ergebnis streut.

## Stufe 3: Anpeilen pro Pixel (Plan)

Statt 16 Proben von einem Punkt je Sonde schießt **jeder Texel** (halbe Auflösung) in RC_TRACE zusätzlich
**einen** Anpeil-Strahl von seinem eigenen Ursprung. Damit:
- Die Sonde mittelt über die Ursprünge aller ihrer Pixel, wie die Zufallsstrahlen es auch tun.
  Das behebt die stehenden Flecken grundsätzlich.
- Die Sonde bekommt so viele Anpeil-Proben wie Pixel: 64–255 an der Wand der Startkamera,
  ≥ 512 nah am Block statt 16. Das senkt auch das Rauschen nah am Block.

Ablauf:
1. **RC_TRACE**, je Texel nach dem Zufallsstrahl:
   - Emitter nach Leistung / Abstand² wählen (wie heute, vom Texel-Ursprung aus).
   - Punkt auf dem Quader wählen, Schattenstrahl schießen.
   - Trifft er die Instanz: Beitrag `L / (q_nee + q_ray)` mit Richtung d.
   - Der Beitrag wird an Platz k der Sonde gespeichert (k = Strahlindex aus dem Zähler, den RC_TRACE schon hat),
     höchstens 128 je Sonde.
   - Eine Probe: 2 Wörter, Richtung als Oktaeder 2 × 16 Bit plus RGB9E5.
   - Puffer in gBins: 4096 × 128 × 2 Wörter ≈ 4 MB, für alle Ansichten gemeinsam, da er je Bild neu gefüllt wird.
2. **MIS** wie Stufe 2, nur mit den echten Zahlen je Bild:
   - q_ray = Strahlen der Sonde / 2π.
   - q_nee = min(Strahlen, 128) · Wahl · Quader-pdf.
3. **RC_EMISSIVE** (eine Gruppe je Sonde, 64 Threads = 64 Normalen):
   - Liest die gespeicherten Proben der Sonde und summiert `Beitrag · max(0, n·d)` je Normale.
   - Teilt durch die Zahl der Proben, mittelt zeitlich wie heute (RC_NEE im State).
   - Die 16 Sondenproben und der Ursprung RC_NEE_ORIGIN fallen weg.
4. RC_IRRADIANCE unverändert: Bins + Anpeilen.

Kosten (Schätzung):
- Ein zusätzlicher Strahl je Texel, etwa so teuer wie der heutige Strahlenpass: +0,6 bis 0,9 ms Release.
  Falls zu teuer: nur jeder zweite Texel. Das wird gemessen und genannt.
- RC_EMISSIVE: Proben × 64 Normalen, etwa 0,1–0,3 ms.
- Speicher +4 MB gemeinsam. Die Speichertestgrenzen 170/250 MB werden damit überschritten
  (heute 167 MB bei einer Ansicht). Die Grenzen müssen angehoben werden, das nenne ich im PR.

Abnahme wie oben:
- Wand Startkamera ≤ ¼.
- Keine stehenden Flecken: Helligkeitsunterschied innerhalb des Rauschens Original/Original, also max. 3–4/255.
- Nah am Block und west nicht schlechter als das Original.
- DX11 + Vulkan, Release-Kosten.
Sonst anhalten.
