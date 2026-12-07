# Post Mortem – Flackern und Schleier an der weißen Wand (Room 2)

7. Dezember 2026

## Kurzfassung

Nach `POSTMORTEM_GI_FLIMMERN.md` blieben in `Room 2` zwei Fehler: Die glatte
weiße Wand flackert, und ein Würfel, der mit 1 m/s an ihr entlangfährt, zieht
einen dunklen Schleier hinter sich her. Diese Runde sollte beides beheben.

**Das Ziel wurde nicht erreicht.** Drei Änderungen machen Teilfälle messbar
ruhiger. Die beiden Fälle, die der Nutzer im Play-Modus sieht, sind geblieben:

- Die Wand flackert beim Drehen, besonders dicht vor ihr.
- Der Würfel zieht weiter einen Schatten hinter sich her.

Die Arbeit wurde auf Wunsch des Nutzers beendet. Sein Urteil: Das Bild ist nicht
das, was er erwartet hatte, und der Aufwand stand nicht im Verhältnis.

## Ursachen

### 1. Flackern bei stehender Kamera: wechselnde Strahlrichtungen (behoben)

Jede Probe nahm in jedem Bild neue Richtungen, der Mittelwert wanderte langsam.
Mit eingefrorenen Richtungen fiel das langsame Flackern von 0,43–0,48 auf 0,04
(von 255). Probe-Position und Zellen hatten keinen Anteil.

### 2. Flackern bei bewegter Kamera: Klemmung des Verlaufs (teilweise behoben)

Der lange Verlauf (23 Bilder) wird auf den Wertebereich eines kurzen
(6 Bilder) gezogen, damit der Schleier kürzer wird. Bei Kamerabewegung rauscht
der kurze Verlauf, und die Klemmung überträgt dieses Rauschen ins Bild. Deshalb
half auch ein längerer Verlauf nicht. GTAO und SSR waren unbeteiligt.

### 3. Dicht an der Wand: vermutlich zu wenig Verlauf (offen)

Bei schneller Drehung 1 m vor der Wand half keine getestete Einstellung von
Klemmung und Verlaufslänge. Wahrscheinlich kommt ständig neue Wandfläche ins
Bild, für die es noch keinen gemittelten Wert gibt. Das ist nicht nachgewiesen.

### 4. Schleier: Gather-Strahlen, die den Würfel treffen (offen)

Ignorieren diese Strahlen den Würfel, sinkt der Schleier von rund 6 auf 0,95.
Sein Lichtanteil steckt im selben Verlauf wie das ruhige Raumlicht. Das Material
der Wand (Metallic 0,5) verstärkt ihn, verursacht ihn aber nicht.

### Der Kern

Punkt 2 und 4 hängen am selben Regler. Reagiert die Wand schnell, flackert sie;
ist sie ruhig, zieht der Schatten nach. Klemmung und Verlaufslänge tauschen nur
das eine gegen das andere.

## Was geändert wurde

| Änderung | Wirkung | Preis |
|---|---|---|
| Richtungsfolge wiederholt sich alle 8 Bilder, solange die Kamera steht (`SC_PROBE_REST_CYCLE`) | langsames Flackern 0,47 → 0,06 | keiner gemessen |
| Schneller Verlauf mit Klemmung (`ScGatherClampToFast`), jetzt eng nur dort, wo Strahlen Bewegtes treffen | 4,5 m Abstand, ohne Würfel: Drehen 0,17 → 0,09, Gehen 0,21 → 0,15 | Lampe aus: halb dunkel nach 1,1 statt 0,7 s |
| Bis zu 8192 Strahlen von der Kamera in alle Richtungen erfassen Flächen außerhalb des Bildes (`ScLookAround`, Idee des Nutzers) | erster Blick: Helligkeit wandert 3,4–3,7 → 1,2–1,7 Stufen | 0,1 bis 0,4 ms GPU-Zeit (GTX 1660) |

Geändert sind `shaders/surface_cache_gather.hlsl`,
`shaders/surface_cache_update.hlsl` und für den schnellen Verlauf
`SurfaceCachePass.cpp` und `SurfaceCacheTypes.hpp` in `addons/surface_cache`. Die
Tests laufen durch, Vulkan und DX11 sind gemessen.

## Was nicht erreicht wurde

Letzte Messung, 1,05 m vor der Wand, Vulkan. Zweite Differenz von Bild zu Bild an
festen Wandpunkten, kleiner ist ruhiger:

| Drehung | Klemmung überall eng | jetzt | beste Einstellung | ohne GI |
|---|---|---|---|---|
| 0,8°/Bild, ohne Würfel | 0,26 | 0,19 | 0,16 | 0,03 |
| 0,8°/Bild, Würfel fährt | 0,29 | 0,28 | 0,17 | 0,03 |
| 2,2°/Bild, ohne Würfel | 0,49 | 0,49 | 0,46 | 0,06 |
| 2,2°/Bild, Würfel fährt | 0,53 | 0,51 | 0,48 | 0,06 |

„Beste Einstellung“ heißt: keine Klemmung, keine Verlaufskürzung an Bewegtem,
Verlauf bis 48 Bilder. Ohne Klemmung stieg die Verzögerung hinter dem Würfel von
0,35–0,39 auf 0,50 s. Es ist also keine Lösung.

Im Play-Modus mit fahrendem Würfel wirkt die Änderung an der Klemmung fast nicht:
Dort treffen genug Strahlen den Würfel, und die enge Klemmung bleibt aktiv.

## Was verworfen wurde

- **Kürzerer Verlauf:** Bis 12 Bilder bleibt der Schleier gleich, das Flackern
  steigt. Erst 8 und 5 Bilder verkürzen ihn, bei fünf- bis neunfachem Flackern.
- **Verlauf 48 Bilder:** Im bekannten Raum nur 10 bis 15 % ruhiger, nach dem
  Ausschalten einer Lampe dauern 90 % der Änderung rund 4 statt 3 s.
- **Richtungszyklus auch bei bewegter Kamera:** Der Restfehler klebt am
  Bildschirm (0,61 → 1,05).
- **Raumlicht und Würfelanteil getrennt mitteln:** nicht gebaut. Geschätzt würde
  es den Schleier etwa halbieren, nicht beseitigen.

## Was im Vorgehen falsch lief

1. **Der Fall des Nutzers wurde zuletzt gemessen.** Fast alle Messungen zur
   Kamerabewegung liefen aus 4,5 m Abstand und ohne Würfel. Der Nutzer prüft im
   Play-Modus mit fahrendem Würfel, auch nah an der Wand. Dass die Verbesserung
   dort nicht greift, fiel erst nach dem Einbau auf.
2. **Bekannte Lehren wurden nicht angewandt.** Das vorige Post-Mortem nennt die
   Klemmung des Verlaufs als zurückgenommene Ursache für Flimmern und verlangt,
   in Bewegung und im Play-Modus zu prüfen. Trotzdem kam wieder eine Klemmung
   hinein, die es in Lumen nicht gibt, und sie verursachte wieder Flackern.
3. **Messfehler kosteten Runden.** Gemeinsame Vergleichsbilder überdeckten alle
   Unterschiede zwischen den Varianten. Das Testskript startete für DX11 den
   Vulkan-Editor. Ein Test mit geleertem Cache überschätzte den Nutzen der
   Vorab-Erfassung.
4. **Die Grundsatzfrage kam zu spät.** Dass Ruhe und schnelle Reaktion am selben
   Regler hängen, war nach der Messreihe zur Verlaufslänge absehbar. Dort hätte
   die Entscheidung des Nutzers über den weiteren Weg stehen müssen, nicht erst
   nach zwei weiteren Änderungen.

## Lehren

1. **Zuerst den Fall des Nutzers nachstellen:** seine Kamera, Play-Modus, alles
   in Bewegung, was bei ihm in Bewegung ist. Erst danach Varianten vergleichen.
2. **Abnahme vorher festlegen.** Vor der ersten Änderung klären, welches Bild als
   gut gilt, und nach jedem Schritt den Nutzer schauen lassen.
3. **Die Messung selbst prüfen.** Reagiert eine Kennzahl auf keine Änderung, ist
   sie verdächtig. Ein Lauf ohne GI und eine Wiederholung des Ausgangsstands
   gehören in jede Reihe.
4. **Bei einem Zielkonflikt anhalten.** Wenn jeder Regler nur ein Symptom gegen
   das andere tauscht, hilft kein Feintuning mehr.
5. **Vor jeder GI-Änderung die vorhandenen Post-Mortems lesen.**

## Falls es weitergeht

Kein weiteres Feintuning an Klemmung oder Verlaufslänge. Aussichtsreicher ist es,
das Licht fester Räume vorzuberechnen und nur Bewegtes live zu rechnen.
Vorberechnetes Licht liegt fest auf der Wand und rauscht beim Drehen nicht. Nach
Änderungen an Lampen oder Wänden muss es neu berechnet werden. Ob der Schatten des
Würfels damit sauber mitläuft, ist offen. Es wäre eine Abkehr vom reinen
Lumen-Weg und sollte als kleiner Versuch an einem Raum beginnen, den der Nutzer
abnimmt, bevor mehr gebaut wird.

Weitere Messwerte: `doc/PLAN_GI.md`, Abschnitt „Weiße Wand in Room 2“.
