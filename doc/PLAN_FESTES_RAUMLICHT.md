# Plan: Festes Raumlicht (ruhiges zurückgeworfenes Licht)

Stand: 2026-12-07. **Nur Plan, nichts gebaut, kein Code geändert.** Jeder Schritt
beginnt erst nach ausdrücklicher Freigabe durch den Nutzer.

Vorher lesen: `POSTMORTEM_GI_WEISSE_WAND.md`, `POSTMORTEM_GI_FLIMMERN.md`.

## Ziel

Lampen und leuchtende Materialien dürfen überall stehen, mit jeder Range. Wände,
Decken und Böden bleiben dabei ruhig, auch nah davor, beim Drehen und im Play-Modus
mit fahrendem Würfel.

**Maßstab für das Aussehen ist die heutige GI.** Der Nutzer findet ihr Bild deutlich
besser als das Licht der Reflection Probe. Das feste Licht muss genauso aussehen und
dabei ruhig sein, sonst wird es nicht eingebaut.

## Ausgangslage

Beobachtungen des Nutzers in `Room 2`:

| Lichtquelle | Flecken auf der weißen Wand |
|---|---|
| Spotlight | nein |
| Punktlicht in der Raummitte, große Range | nein |
| dasselbe Punktlicht, kurze Range | ja |
| Punktlicht dicht an der Decke | ja |
| leuchtendes Material | ja |

Deutung: Sichtbar wird es immer dann, wenn wenig direktes Licht die Wand erreicht.
Das direkte Licht ist exakt. Das zurückgeworfene Licht wird in jedem Bild mit
wenigen zufälligen Strahlen neu geschätzt, und dieser Teil flackert. Ohne GI ist die
Wand praktisch ruhig (0,03 statt 0,19–0,28 bei langsamer Drehung, 1 m vor der Wand).

Die automatische Belichtung in `Room 2` ist an. Sie hellt dunkle Räume auf und
verstärkt dabei vermutlich auch die Flecken. Die Ursache ist sie nicht: Gemessen
wurde mit fester Belichtung.

## Idee

Ein **Lichtgitter** im Raum: feste Punkte etwa alle 0,5 m. Jeder Punkt speichert, wie
viel zurückgeworfenes Licht aus welcher Richtung ankommt.

1. Die Grafikkarte sammelt für jeden Punkt über viele Bilder sehr viele Strahlen.
2. Ist der Wert fertig, wird er **eingefroren**. Danach ändert er sich nicht mehr.
3. Jeder Bildpunkt mischt die umliegenden Gitterpunkte weich.

Die Punkte liegen fest im Raum und nicht am Bildschirm. Drehen und Gehen ändern sie
deshalb nicht, und neu sichtbare Wand hat sofort ihren fertigen Wert. Genau daran
scheitert das heutige Verfahren.

**Bewegte Objekte werden beim Sammeln ausgelassen.** Damit kann der Würfel im
zurückgeworfenen Licht keinen Schleier mehr ziehen. In einem früheren Versuch sank der
Schleier von rund 6 auf 0,55, als alle GI-Strahlen den Würfel ignorierten.

## Raumlicht-Box

Das feste Licht gilt nicht global, sondern in Boxen, die der Nutzer wie eine Reflection
Probe um einen Raum zieht. Mehrere Boxen sind möglich, bei kleinen Szenen auch eine um
alles. Es ist eine eigene Komponente: Die Reflection Probe hat einen Messpunkt und
bleibt für Spiegelungen zuständig, die Raumlicht-Box hat Tausende.

Jede Stelle im Bild bekommt ihr zurückgeworfenes Licht aus **einer** Quelle.
Entscheidend ist, wo die Fläche liegt, nicht wo die Kamera steht:

| Kamera | Fläche | Quelle | Flackern |
|---|---|---|---|
| egal | in der Box | festes Raumlicht | nein |
| egal | außerhalb | heutige GI | wie heute |

Nur im Übergang am Rand der Box, etwa an einer offenen Tür, werden beide weich
gemischt. Sind beide Bereiche im Bild, laufen auch beide Verfahren.

Zwei Regeln aus einem Test mit der Reflection Probe (2026-12-07). Dort war der
geschlossene Raum ohne GI überall hell, weil Himmelslicht auf die Wände kam:

- **Die Box schließt Wände, Boden und Decke sicher ein.** „Auto Size“ der Reflection
  Probe endet 2 cm davor, die Flächen liegen dann außerhalb.
- **Der Himmel springt in der Box nie als Ersatz ein.** Fehlt ein Wert, zählt ein
  gültiger Nachbarpunkt. Himmelslicht kommt nur über Strahlen, die wirklich
  hinausfinden.

## Was es kann und was nicht

| Fall | Verhalten |
|---|---|
| Lampe im Editor verschoben, Range oder Farbe geändert | Gitter rechnet neu, geschätzt wenige Sekunden |
| leuchtendes Material auf einem festen Objekt | wird mitgerechnet und ist danach ruhig |
| festes rotes Objekt wird angestrahlt | färbt die Wand rötlich, wie heute, aber ruhig |
| bewegtes rotes Objekt wird angestrahlt | **fehlt**: färbt die Wand nicht |
| Würfel, Spielfigur | bekommen das Raumlicht, normale Schatten der Lampen bleiben |
| Würfel verdeckt zurückgeworfenes Licht | **fehlt**: kein weicher Schatten daraus; nah am Boden helfen GTAO und Kontaktschatten |
| Lampe wird im Spiel geschaltet | direktes Licht sofort, zurückgeworfenes folgt verzögert |
| Lampe bewegt sich im Spiel (Sammelobjekt, Taschenlampe) | direktes Licht und Schatten ja, zurückgeworfenes Licht **fehlt** (siehe unten) |
| Tür öffnet sich, Wand wird zerstört | zurückgeworfenes Licht ändert sich erst nach Neuberechnung |
| ständig wandernde Sonne | nicht geeignet, dort bleibt die heutige GI |
| feine Details unter etwa 0,5 m | weicher als heute |

### Bewegte Lampen

Trägt der Spieler eine Lampe in die Box, wird hell, was sie direkt anleuchtet. Die helle
Wand erhellt aber nicht den restlichen Raum. In dunklen Räumen fällt das auf, in
beleuchteten kaum.

Als Ausbau möglich ist eine Mischung: Das feste Licht bleibt, und die GI rechnet nur den
Anteil bewegter Lampen live dazu. Ohne bewegte Lampe ist dieser Anteil null und die Wand
ruhig. Mit bewegter Lampe kann ihr Anteil flackern wie heute, und beide Verfahren kosten
Zeit. Deshalb wäre es eine Einstellung pro Lampe:

| Einstellung | zurückgeworfenes Licht | Flackern |
|---|---|---|
| nur direkt (Vorgabe) | nein | nein |
| live | ja | möglich |

Die heutige GI wird **nicht entfernt**. Pro Szene gibt es eine Auswahl zwischen
„Live“ und „Festes Raumlicht“.

## Was schon da ist

| Baustein | Stand |
|---|---|
| Strahlen gegen die Szene auf der GPU (DX11, Vulkan) | vorhanden, `surface_cache_trace.hlsl` |
| Licht am Treffer, mit Lampen, Leuchten und weiteren Lichtsprüngen | vorhanden im Surface Cache |
| Übergabe an die Materialien | vorhanden: eine GI-Textur (`TexSlots::GlobalIllumination`), die PBR-Shader bleiben gleich |
| Ablage gebackener Daten mit Kennung „veraltet“ | vorhanden bei den Reflection Probes (`.kprobe`) |
| Zweiter UV-Satz für Lightmaps | fehlt |
| Kennzeichen „bewegt sich“ | fehlt; die BVH kennt nur „seit einigen Bildern unbewegt“ |

## Geprüfte Alternativen

- **Lightmaps** (Licht als Textur auf jeder Fläche): schärfste Qualität. Nötig wären
  automatische UV-Abwicklung, ein Atlas je Objekt, neue Bindungen in allen Shadern und
  eine Lösung für Nähte. Bewegte Objekte brauchten zusätzlich ein Gitter. Möglicher
  späterer Ausbau, falls das Gitter zu weich ist.
- **Zellen des Surface Cache einfrieren:** wenig Aufwand, aber die Zellen direkt zu
  zeigen ergab früher harte Blöcke. Verworfen.
- **Nur helle Flächen gezielt abtasten:** hilft nicht, wenn jedes zurückgeworfene
  Licht unruhig ist. Verworfen.

Das Gitter ist nicht Lumen. Vorbilder sind die Volumetric Lightmap der Unreal Engine
(Shader lokal vorhanden: `VolumetricLightmapShared.ush`) und das veröffentlichte
Verfahren DDGI, das auch die Sichtbarkeit je Gitterpunkt speichert. Das weicht von der
bisherigen Regel „nach Lumen“ ab und braucht die Zustimmung des Nutzers.

## Schritte

### Schritt 1: Versuch, nur Room 2

Eigener Branch in einem eigenen Arbeitsordner, der Editor des Nutzers bleibt unberührt.

- Gitter mit fester Box um den Innenraum: etwa 41 × 7 × 21, also rund 6000 Punkte.
- Je Punkt: Licht nach Richtung und Entfernung zur nächsten Fläche je Richtung. Die
  Entfernung soll verhindern, dass Licht durch Wände leckt.
- Sammeln mit festem Strahlbudget pro Bild, dann einfrieren. Knopf „neu berechnen“.
- Der Würfel ist im Versuch fest als „bewegt“ eingetragen.
- Ein Durchgang schreibt das Ergebnis in die vorhandene GI-Textur.
- Außerhalb der Box läuft die heutige GI weiter, mit weichem Übergang an der Tür.
- Umschalter Live/Fest zum direkten Vergleich.

Kein Speichern, keine fertige Bedienung, keine anderen Szenen.

**Aufwand:** mittel. Neuer C++-Code und neue Shader, also Builds (nur mit `-j2` und
nach Freigabe).

**Danach entscheidet der Nutzer am Bild.** Kein weiterer Schritt ohne sein Ja.

### Schritt 2: Alltagstauglich

- Automatisch neu rechnen, wenn sich Lampen, Materialien oder feste Objekte ändern.
- Regel, was als bewegt gilt (Frage 1 unten).
- Steuerung im Editor, jeweils mit brauchbarer Vorgabe:
  - Szene: GI aus, Live oder Festes Raumlicht.
  - Raum: Raumlicht-Box über Hierarchie und Inspector, mit Knopf zum Berechnen und
    Anzeige „veraltet“ wie bei der Reflection Probe.
  - Objekt: automatisch, fest oder bewegt.
  - Lampe: zurückgeworfenes Licht an oder aus, dazu die Stärke.
  - Auch aus Scripts erreichbar (Umschalten, neu berechnen).
- „Live“ für einzelne Lampen oder Objekte innerhalb eines festen Raums braucht den
  Ausbau unter „Nur bei Bedarf“.
- Geschaltete Lampen im Spiel: Gitter rechnet live nach.
- Prüfung in `Room 0`, `Room 1` und `car`.

### Schritt 3: Speichern und Export

- Fertiges Gitter neben den Probes ablegen, beim Laden sofort da.
- „Veraltet“-Anzeige, Mitnahme in den Spiel-Export, MCP-Werkzeug, Dokumentation.

### Nur bei Bedarf

- Zurückgeworfenes Licht bewegter Lampen live dazu, pro Lampe wählbar (siehe „Bewegte
  Lampen“). Ob das in den Kern des Plans gehört, hängt von Frage 4 ab.
- Weicher Schatten und Farbe bewegter Objekte im Raumlicht: ihr Anteil wird live
  berechnet und zum festen Licht addiert. Nur dieser Anteil könnte dann noch rauschen
  oder nachziehen.
- Getrennte Gitterwerte je schaltbarer Lampe, damit Schalten sofort wirkt.
- Lightmaps für feinere Details.

## Abnahme von Schritt 1

Der Nutzer prüft im Play-Modus mit fahrendem Würfel, nah an der Wand, beim Drehen:

1. Punktlicht dicht an der Decke
2. Punktlicht in der Raummitte mit kurzer Range
3. leuchtendes Material

Dazu in allen drei Fällen:

- Umschalten zwischen Live und Fest: Das Bild bleibt gleichwertig, hinten im Raum ist es
  ebenso dunkel.
- Blick von draußen durch die Tür in den Raum und von drinnen hinaus: keine Kante, kein
  Helligkeitssprung.
- Mit einer bewegten Lampe in den Raum gehen: Reicht das direkte Licht?

Vorher werden dieselben Fälle gemessen, mit denselben Verfahren wie bisher:

| Messung, 1 m vor der Wand | heute | ohne GI | Ziel |
|---|---|---|---|
| langsame Drehung (0,8°/Bild), Würfel fährt | 0,28 | 0,03 | höchstens 0,06 |
| schnelle Drehung (2,2°/Bild), Würfel fährt | 0,51 | 0,06 | höchstens 0,12 |
| Schleier hinter dem Würfel | 5–6,5 | – | höchstens 1,5 |

Dazu: kein sichtbares Gittermuster, kein Licht durch Wände, GI nicht teurer als heute
(rund 3,4 ms in `Room 2`). Gemessen wird auf Vulkan und DX11.

Die heutigen Werte stammen von den früheren Punktlichtern in `Room 2`. Für die drei
Fälle oben wird der Ausgangswert vor dem Vergleich neu gemessen.

**Das Urteil des Nutzers geht vor.** Sind die Zahlen gut und das Bild nicht, gilt der
Versuch als gescheitert.

## Abbruch

Der Versuch endet ohne Einbau, wenn

- die Wand trotz eingefrorenem Gitter sichtbar flackert,
- Licht durch Wände, ein Gittermuster oder eine Kante an der Tür sichtbar bleibt und
  ein Korrekturversuch nicht reicht,
- der Raum schlechter aussieht als mit der heutigen GI,
- dem Nutzer das Bild nicht gefällt.

Es gibt keine Verlängerung durch Feintuning. Dann folgt ein kurzer Bericht, und der
Nutzer entscheidet neu.

## Risiken

| Risiko | Gegenmittel |
|---|---|
| Licht leckt durch dünne Wände | Entfernung je Richtung speichern; die Wände in `Room 2` sind 0,5 m dick und mehr |
| Gitterpunkte liegen in Wänden | erkennen und beim Mischen auslassen |
| Kante an der Tür zwischen festem Licht und GI | beide rechnen mit denselben Strahlen; weicher Übergang |
| Raum wirkt flacher, weil der Würfel kein Raumlicht verdeckt | GTAO und Kontaktschatten; erst ansehen, dann entscheiden |
| Das Licht am Treffer kommt aus dem Cache und schwankt selbst | über viele Bilder sammeln, erst danach einfrieren |
| Große Außenszenen brauchen zu viele Punkte | nur Boxen um Innenräume, draußen bleibt die heutige GI |

## Geschätzte Kosten

Schätzungen, nicht gemessen:

- **Rechenzeit nach einer Änderung:** 1000 Strahlen je Punkt ergeben rund 6 Millionen
  Strahlen. Bei 64 000 pro Bild sind das etwa 100 Bilder. Mit mehreren Lichtsprüngen
  also einige Sekunden, in denen das Licht sichtbar nachzieht.
- **Im laufenden Spiel:** vermutlich günstiger als heute, weil Sammeln, Filtern und
  Verlauf für das Bild entfallen. Sind Box und Außenbereich zugleich im Bild, ist
  die Ersparnis kleiner.
- **Speicher:** für `Room 2` unter 10 MB.

## Offene Fragen an den Nutzer

Nur Frage 4 sollte vor Schritt 1 beantwortet sein.

1. **Was gilt als bewegt?** Vorschlag: automatisch alles mit Script, Physik oder
   Animation, dazu ein Haken im Inspector für Ausnahmen.
2. **Schaltbare Lampen im Spiel:** Reicht es, wenn das zurückgeworfene Licht etwas
   später folgt?
3. **Weicher Schatten des Würfels:** Stört es, wenn er im zurückgeworfenen Licht fehlt?
   Das lässt sich am besten am Bild von Schritt 1 beantworten.
4. **Bewegte Lampen:** Gibt es im Spiel Taschenlampen, Fackeln oder leuchtende
   Gegenstände, die sich bewegen, und sollen sie den Raum auch indirekt erhellen? Wenn
   ja, gehört die Mischung schon in den Versuch.
