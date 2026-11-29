# Post Mortem – Flimmern und Flecken der Surface-Cache-GI

29. November 2026

## Kurzfassung

Die indirekte Beleuchtung (Surface-Cache-GI, Final Gather) flimmerte in der
Szene `Room 2` über zwei Tage hinweg in immer neuen Formen: zellgroße Blöcke,
helle Punkte, kochende Flecken auf Wänden, runde Lichtflecken neben bewegten
Lampen und ein Licht, das Änderungen nur träge folgte. In der Szene `car` trat
das kaum auf.

Die Ursache war keine einzelne Stelle. Es waren mehrere Abweichungen vom
Vorbild Lumen (Unreal Engine 5.3), teils als eigene Erfindungen eingebaut, um
ein Symptom zu dämpfen, die jeweils ein neues Symptom erzeugten. `Room 2` ist
dabei der schwierigste denkbare Fall: fast nur indirekt beleuchtet, durch
kleine, sehr helle Lichtflecken (Punktlicht in einem hüpfenden Sammelobjekt,
ein Spot auf den Boden) auf weißen Flächen.

Behoben wurde es, indem die GI Schritt für Schritt auf den Aufbau von Lumen
gebracht wurde. Die Quellen von Lumen liegen lokal lesbar unter
`E:\Program Files\Epic Games\UE_5.3` (Shader und C++ mit den Standardwerten).
Seitdem gilt: keine eigenen Verfahren, jede Änderung mit der Lumen-Stelle
begründen, Abweichungen ausdrücklich benennen.

Verbleibend: In `Room 2` ist ein leichtes Restflimmern sichtbar. Lumen
glättet nach der GI zusätzlich mit TSR, das der Engine fehlt.

## Symptome (in der Reihenfolge, in der sie auftraten)

1. Dunkle Flecken, die hinter dem laufenden Spieler nachziehen.
2. „Katastrophal“: lauter helle Punkte, die Spielfigur rauscht stark.
3. Zellgroße, scharfkantige Blöcke auf den Wänden beim Laufen.
4. Flackernde Rechtecke von etwa 56 Pixeln an der Rückwand.
5. Weiche, kochende Flecken auf indirekt beleuchteten Wänden, sobald sich die
   Kamera bewegt (mit ruhender Kamera war das Bild ruhig).
6. Runde, helle orangefarbene Flecken an der Wand, sobald ein hüpfendes
   Sammelobjekt mit Punktlicht in der Nähe ist.
7. Licht, das einer Änderung (Licht an/aus, Raum öffnen) erst nach rund einer
   Sekunde folgt.

## Ursachen

### 1. Eigene Glättungsverfahren statt Lumens Aufbau

Der erste Final Gather las das Licht aus der Zelle des Caches am sichtbaren
Bildpunkt. Jede Schwäche einer Zelle (Kanten, Schnitte, alte Werte nach einer
Bewegung) war damit direkt im Bild. Die Gegenmittel waren eigene Erfindungen:

- **Aufteilung in Nah- und Fernlicht:** Fernes Licht aus der Zelle, nahes über
  kurze Strahlen. Die Zellen unterschieden sich bis zum Faktor zwei, das ergab
  die Blöcke (Symptom 3).
- **Kappen und Verteilen des Überschusses:** Ein heller Strahl wurde auf das
  Vierfache der anderen gekappt, der Rest als Kasten über 7 × 7 Probes
  verteilt. Der Kasten war als Rechteck sichtbar (Symptom 4), später als weicher
  Fleck.
- **Klemmen des Verlaufs** wie bei TAA: Am Eingang in `car` lagen nur ein oder
  zwei Probes auf der Fläche, ihre Streuung war nahe null, der Verlauf wurde auf
  den verrauschten Wert gezwungen – extremes Flimmern. Zurückgenommen.
- **Verlaufskürzung um bewegte Objekte** auf etwa 4 Bilder: gerade an den
  Sammelobjekten wurde dadurch kaum gemittelt, jeder helle Strahl kam
  ungedämpft durch (Symptom 6).

### 2. Glätten erst nach dem Zusammenrechnen

Die Probes mittelten ihre Strahlen sofort zu einem Wert und glätteten danach
über Nachbarn. Ein heller Fleck, den nur einer von 16 Strahlen trifft, wird
so zu einem Fleck in der Größe der Glättung (Symptom 5). Lumen filtert
stattdessen **je Richtung**: dieselbe Richtung der Nachbar-Probes wird
gemittelt, bevor zusammengerechnet wird.

### 3. Licht am Treffer selbst ausgewürfelt

Traf ein Strahl eine Zelle ohne gespeichertes Direktlicht (an bewegten
Objekten ständig), würfelte er selbst ein Licht aus. Dicht am Punktlicht
brachte dieser eine Strahl extrem viel Licht (Symptom 6). Lumens Probes lesen
nur den Surface Cache.

### 4. Weiße Wand mit 100 % Rückstrahlung

Der Cache nahm als Rückstrahlung nur die Grundfarbe, ohne Metall und ohne
Grenze. Die Wand in `Room 2` hat Weiß 1,0: Sie gab bei jedem Lichtsprung alles
zurück, jeder Ausreißer wurde über die Sprünge weitergetragen. Lumen rechnet
`Grundfarbe × (1 − Metall) + Glanzanteil` und begrenzt auf 0,99 („sonst
explodiert Mehrfach-Bounce“). Das war für `Room 2` der entscheidende
Unterschied zu `car` (das von Sonne und Himmel gleichmäßig beleuchtet ist).

### 5. Keine Kappung je Strahl

Lumen kappt jeden Strahl hart auf `MaxRayIntensity` 40, bezogen auf die
Belichtung. Das fehlte.

### 6. Zu wenig Wirkung pro Strahl

16 Strahlen pro Probe über die Halbkugel, gleichmäßig verteilt: die kleinen
hellen Flecken in `Room 2` wurden nur selten getroffen. Lumen hat dasselbe
Budget pro Pixel, aber 64 Richtungen pro Probe über die Kugel und schickt die
Strahlen per Importance Sampling dorthin, wo im letzten Bild Licht war.

### 7. Verlauf und Reaktion

Der Verlauf im Bild betrug 48 Bilder: ruhig, aber träge (90 % eines
Lichtsprungs nach 69 Bildern). Lumen nimmt 10 Bilder, glättet danach aber mit
TSR noch einmal. Ohne TSR flackerte `Room 2` mit 10 Bildern wieder leicht.

## Lösung (Commits auf `feature/gi-resolve`)

| Commit | Inhalt (alles nach Lumen, UE 5.3) |
|---|---|
| `30f966e` | Screen Probes; Filter je Richtung (`LumenScreenProbeFiltering`, 3 Durchgänge, Winkelgewicht 10°); Treffer liest nur das gespeicherte Zell-Licht; Cache-Albedo `base·(1−metal)+spec·0,45`, höchstens 0,99; Kappung je Strahl `MaxRayIntensity` 40 mit der Belichtung aus der App |
| `e202392` | Phase A: Probe je 16 × 16 Pixel mit Jitter, 8 × 8 Richtungen über die Kugel (`EquiAreaSphericalMapping`), SH3 je Probe, Pixel mischen 4 Probes |
| `18004d7` | Phase B: Importance Sampling (`ScreenProbeGenerateRaysCS`, Composite mit Teilung der stärksten Richtungen) |
| `e26ee6d` | Phase C: adaptive Probes an Kanten und Eingängen (`ScreenProbeAdaptivePlacementCS`, `CalculateUpsampleInterpolationWeights`) |
| `be45e02` | Verlauf 20 Bilder mit Editor-Regler, Lumens Fast Update an bewegten Treffern |

Zurückgenommen bzw. verworfen: Nah/Fern-Aufteilung, Überschuss-Verteilung,
History-Klemmung, Verlaufskürzung um Mover, Kurzzeitwert am Treffer (brachte
keine schnellere Reaktion), Qualitätsstufe „Hoch“ (Probe je 8 Pixel: 2,7-fache
GPU-Zeit, kein sichtbarer Unterschied).

## Warum es jetzt geht

- Ein heller Fleck, den nur wenige Strahlen treffen, wird je Richtung mit den
  Nachbar-Probes gemittelt statt als Fleck verteilt.
- Importance Sampling lenkt die Strahlen auf die hellen Stellen; sie werden
  öfter getroffen, das Einzelbild ist ruhiger.
- Die Kappung nimmt den extremen Ausreißern die Spitze.
- Der Cache verstärkt Ausreißer nicht mehr über die Lichtsprünge (Albedo ≤ 0,99,
  Metall zählt).
- Kein Strahl würfelt mehr selbst Licht aus; bewegte Lampen erzeugen keine
  Spritzer.
- Adaptive Probes halten Kanten und Eingänge sauber trotz 16-Pixel-Kacheln.
- Mit ruhigerem Einzelbild reicht ein kürzerer Verlauf (20 statt 48 Bilder,
  90 % eines Lichtsprungs nach 51 statt 69 Bildern); Fast Update lässt bewegte
  Objekte sofort folgen.

Release-Tests des Nutzers: „alles sauber, sehr gut“ (Kappung), Phase A
„super“, Phase B „schön und sauber“, Phase C „sieht sehr realistisch aus“.

## Was offen bleibt

- Leichtes Restflimmern in `Room 2`. Mehr Strahlen helfen kaum (4-fach: kein
  sichtbarer Unterschied). Der Unreal-Weg ist TSR/TAA nach der GI; damit ginge
  auch Lumens Verlauf von 10 Bildern.
- Der geschlossene Drachenraum in `Room 0` wird nicht zuverlässig dunkel bzw.
  manchmal von selbst dunkel.
- Rest-Trägheit im Cache selbst (Direktlicht 4 Bilder, Bounces, Strahlbudget
  je Zelle).

## Lehren

1. **Vorbild lesen statt erfinden.** Jede eigene Glättung hat ein Symptom
   verschoben statt es zu lösen. Erst der konsequente Abgleich mit Lumens
   Quellen (lokal vorhanden) brachte Ruhe.
2. **Den schwersten Fall zuerst messen.** `Room 2` (kleine helle Lichter,
   weiße Flächen, fast nur indirektes Licht) zeigt jede Schwäche; `car` war
   kein Maßstab. Änderungen am Verlauf müssen zusätzlich in `car` am Eingang
   geprüft werden.
3. **In Bewegung prüfen.** Mit ruhender Kamera war `Room 2` ruhig; das Kochen
   entstand erst bei Kamerafahrt (Bench-Fall `KROM_GI_FLICKER_STRAFE`) und im
   Play-Modus.
4. **Materialwerte ernst nehmen.** Albedo 1,0 ist physikalisch unmöglich;
   Lumen begrenzt nicht ohne Grund auf 0,99.
5. **Zahlen und Augen.** Kennzahlen zeigten Trends, aber das Urteil fiel im
   Release-Editor beim Nutzer. Jeder Stand wurde dort abgenommen, bevor er
   committet wurde.
6. **Messläufe schreiben Projektdateien.** Der GI-Bench speichert Szenen beim
   Wechsel. Projektdateien nur mit einer Sicherung direkt vor dem Lauf
   zurückspielen, nie einen älteren Stand.

Details, Messwerte und alle Zwischenschritte: `doc/PLAN_GI.md`.
