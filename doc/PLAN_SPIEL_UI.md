# Plan: Spiel-UI (HUD, Menüs, Texteingabe)

Stand: 2026-12-09. **Schritt 1 (Grundlage), Schritt 2 (UI-Fenster, `ui_edit`) und
Schritt 3 (Menüs) sind abgenommen.** Haupt- und Pausenmenü wurden in Play geprüft.
Jeder weitere Schritt beginnt erst, wenn der Nutzer den vorigen geprüft hat.

## Ziel

HUD, Hauptmenü und Pausenmenü entstehen in einem eigenen Editor-Fenster statt im
Script-Code. Sie sehen bei jeder Auflösung gleich aus.

Vorgaben des Nutzers:

- unabhängig von der Auflösung
- eigenes Addon
- eigener Editor mit Raster
- Objekte zentrieren, links- und rechtsbündig, oben und unten ausrichten
- Größe als eigenes Thema
- Texteingabe
- Farben pro Ecke (Vertexfarben) und Farbübergänge
- eigene Fonts
- Steuerung über MCP
- Scripts können die Werte lesen und schreiben

## Ausgangslage im Code

| Vorhanden | Grenze |
|---|---|
| `DrawScreenText` für Scripts (`addons/text`) | nur Text, Position und Größe in echten Pixeln: auf 4K wirkt alles halb so groß wie in Full HD |
| eine Schrift, einmal mit 48 Pixeln Höhe gebacken | wird größer gezeichnet unscharf; nur ASCII und Latin-1, also kein „€“ und keine deutschen Anführungszeichen |
| Das Projekt liefert keine Textschrift mit, gesucht wird zuerst `fonts/default.ttf`, dann Segoe UI und Arial von Windows | das Aussehen hängt vom Rechner ab |
| Play im Editor zeichnet den Text mit ImGui und der Editor-Schrift | Editor und fertiges Spiel sehen verschieden aus |
| Maus, Tastatur, Gamepad-Tasten | keine Zeichen-Eingabe (Umlaute, Tastaturlayout); Gamepad nur Tasten, keine Sticks; Scripts bekommen nur die Mausbewegung, nicht die Position |
| Events zwischen Scripts (`OnEvent`) | gut geeignet für Knöpfe |
| Arbeitsfläche mit Raster, Zoom und Einrasten (`EditorGraphCanvas.hpp`) | Rasterweite ist fest |
| Escape nimmt dem Game-Reiter den Fokus | stört ein Pausenmenü auf Escape |

## 1. Unabhängig von der Auflösung

Gestaltet wird auf einer gedachten Fläche von **1920 × 1080 Einheiten**. Eine Einheit
ist kein Pixel. Die Grundfläche ist pro Projekt einstellbar (z. B. 1080 × 1920 für
Hochformat), 1920 × 1080 ist die Vorgabe. Sie gilt für alle Layouts des Projekts; der
Editor warnt beim Ändern, weil fertige Layouts dann größer oder kleiner erscheinen.
Beim Zeichnen wird alles mit einem Faktor umgerechnet:

    Faktor = kleinerer Wert aus (Breite / 1920) und (Höhe / 1080)

| Bildschirm | Faktor | Fläche in Einheiten |
|---|---|---|
| 1280 × 720 | 0,67 | 1920 × 1080 |
| 1920 × 1080 | 1 | 1920 × 1080 |
| 3840 × 2160 | 2 | 1920 × 1080 |
| 3440 × 1440 (Ultrawide) | 1,33 | 2580 × 1080 |
| 1280 × 800 (16:10) | 0,67 | 1920 × 1200 |

Bei anderem Seitenverhältnis wird die Fläche breiter oder höher, nie kleiner. Nichts
wird verzerrt, und was auf 1920 × 1080 passt, passt überall.

Wohin ein Element auf der größeren Fläche rutscht, bestimmt sein **Anker**: neun
Punkte (Ecken, Kantenmitten, Mitte) plus „strecken“ waagrecht, senkrecht oder
beides. Ein Lebensbalken unten links bleibt mit demselben Abstand unten links.

Für Ultrawide lässt sich ein Layout wahlweise auf die mittleren 16:9 begrenzen, damit
das HUD nicht am äußersten Rand klebt.

## 2. Größe

Jedes Element hat Breite und Höhe, beide getrennt einstellbar:

| Art | Bedeutung | Beispiel |
|---|---|---|
| **Fest** (Standard) | feste Einheiten, wächst mit dem Bildschirm | Knopf 320 × 72 |
| **Prozent** | Anteil des übergeordneten Elements | Balkenfüllung, halbe Breite |
| **Strecken** | füllt den Platz, mit Abstand zu den Kanten | Abdunkelung hinter dem Menü |
| **Inhalt** | so groß wie Text oder Bild plus Innenabstand | Knopf, der zum Text passt |

Dazu Mindest- und Höchstgröße sowie „Seitenverhältnis halten“ für Bilder.

- **Text in festem Rahmen:** umbrechen, abschneiden mit „…“ oder verkleinern bis zu
  einer Mindestgröße. Das ist wichtig bei übersetzten Texten.
- **Rahmen und Knopfbilder:** Ränder behalten ihre Dicke, nur die Mitte wird
  gestreckt (9-Slice). Runde Ecken werden berechnet und brauchen kein Bild.
- **Lesbarkeit:** Schrift mit 20 Einheiten ist bei 1280 × 720 nur 13 Pixel hoch. Der
  Editor warnt, wenn Text in der kleinsten Vorschau unter 12 Pixel fällt.
- **UI-Größe für Spieler:** später ein Faktor von 80 bis 150 %, wie in vielen Spielen.
  Er wird im Aufbau von Anfang an vorgesehen. Über 100 % wird die Fläche kleiner,
  dann muss das Layout geprüft werden.

## 3. Farben, Vertexfarben und Farbübergänge

Jede Fläche, jedes Bild und jeder Text bekommt eine Farbart:

- **Eine Farbe** mit Deckkraft
- **Verlauf** zwischen zwei Farben: waagrecht oder senkrecht
- **Vier Ecken:** eine Farbe pro Ecke (Vertexfarben)

Bei Text gilt der Verlauf wahlweise pro Buchstabe oder über den ganzen Text. Dazu
Umriss und Schatten, damit Schrift auf hellem Grund lesbar bleibt. Bei Bildern wird
die Farbe mit dem Bild multipliziert.

Technisch: Würden vier verschiedene Eckfarben einfach über zwei Dreiecke
interpoliert, wäre die Diagonale sichtbar. Der Shader mischt deshalb aus allen vier
Ecken. Gemischt wird so, dass ein Verlauf wie im Farbwähler aussieht, mit leichtem
Rauschen gegen Streifen.

Die UI wird nach dem Tonemapping gezeichnet. Belichtung, Bloom, TAA und GI verändern
ihre Farben nicht.

## 4. Fonts

- Schriften (`.ttf`, `.otf`) liegen im Projekt, z. B. in `Assets/Fonts`, und werden
  per Drag-and-drop einem Text zugewiesen. Jeder Text kann eine andere haben.
- Pro Projekt gibt es eine Standardschrift. Die Engine liefert eine frei nutzbare
  Schrift mit, damit ein Spiel auf jedem Rechner gleich aussieht. Welche, wird mit
  dem Nutzer ausgewählt, die Lizenz wird vorher geprüft.
- **Immer scharf:** Buchstaben werden in der Größe erzeugt, in der sie auf dem
  Bildschirm erscheinen, und bei neuer Fenstergröße neu.
- **Alle Zeichen der Schrift:** Sie werden bei Bedarf erzeugt, nicht nur Latin-1.
- Fett und kursiv sind eigene Schriftdateien.
- Nicht enthalten: Schriftsysteme mit verbundenen Zeichen oder Schreibrichtung von
  rechts nach links (z. B. Arabisch).
- Ein Font wandert beim Export ins Spiel. Für die Lizenz eigener Fonts ist der
  Nutzer verantwortlich.

## 5. Elemente

| Element | Schritt |
|---|---|
| Fläche (Farbe, Verlauf, runde Ecken, Rand) | 1 |
| Text | 1 |
| Bild, auch 9-Slice | 3 |
| Balken (Leben, Ausdauer, Laden) | 3 |
| Knopf (normal, Maus darüber, gedrückt, gesperrt) | 3 |
| Textfeld (Texteingabe) | 4 |
| Stapel (ordnet Inhalte neben- oder untereinander an) | 5 |
| Schieberegler, Häkchen, Auswahlliste, Scrollbereich | 5 |

**Textfeld:** Name eingeben, Suche, Passwort. Es braucht Cursor, Auswahl mit Maus und
Umschalttaste, Kopieren und Einfügen, Platzhaltertext, Höchstlänge und „nur Zahlen“.
Dafür bekommt die Plattformschicht eine echte Zeichen-Eingabe, damit Umlaute und das
Tastaturlayout stimmen. Während der Eingabe bekommen Scripts keine Tasten, sonst
läuft die Figur beim Tippen von „W“ los.

## 6. Der UI-Editor

Der Nutzer hat den Entwurf des Fensters am 2026-12-07 gesehen und bestätigt.

Ein eigenes andockbares Fenster wie der Animations- und der Controller-Editor. Es
öffnet sich per Doppelklick auf eine UI-Datei oder über die Komponente am Objekt.

    +--------------------------------------------------------------+
    | Speichern | Raster 10 v | Einrasten | Ausrichten | Vorschau v |
    +-------------+------------------------------------------------+
    | Elemente    |                                                |
    |  HUD        |      Fläche 1920 x 1080 mit Raster,            |
    |   Leben     |      Zoom, Verschieben, Auswahlrahmen          |
    |   Punkte    |      mit Griffen für die Größe                 |
    |  Pause      |                                                |
    +-------------+------------------------------------------------+

Die Werte des gewählten Elements stehen im **normalen Inspector**, wie heute bei
Keyframes. Es entsteht kein zweiter Inspector.

**Raster:** 5, 10, 20 oder 40 Einheiten, abschaltbar. Alt setzt frei, wie in den
anderen Graph-Fenstern. Zusätzlich rasten Elemente an Kanten und Mitten anderer
Elemente ein, mit Hilfslinien.

**Ausrichten:** links, Mitte, rechts, oben, Mitte, unten.

| Auswahl | Wirkung |
|---|---|
| ein Element | richtet am übergeordneten Element oder Bildschirm aus **und setzt den Anker mit** |
| mehrere Elemente | richtet sie aneinander aus, Bezug ist das zuletzt gewählte; Anker bleiben |

Das Mitsetzen des Ankers ist entscheidend: „Rechtsbündig“ bleibt dadurch auch auf
Ultrawide rechtsbündig. Dazu kommen „gleichmäßig verteilen“, „gleiche Breite“ und
„gleiche Höhe“. Die Ausrichtung von Text **innerhalb** seines Rahmens ist eine eigene
Einstellung am Text.

**Vorschau:** Umschalter für 1280 × 720, 1920 × 1080, 3840 × 2160, Ultrawide, 16:10
und 4:3. Optional liegt das aktuelle Spielbild dahinter. Gezeichnet wird mit demselben
Code wie im Spiel, nicht mit ImGui.

**Mehrere Layouts:** Jede geöffnete Datei hat einen eigenen Tab. Ein anderes Layout
lässt sich blass im Hintergrund einblenden, um Überdeckungen zu sehen.

**Bedienung:** Rückgängig, Kopieren, Einfügen, Duplizieren, Pfeiltasten um eine
Einheit (mit Umschalt um zehn), Reihenfolge nach vorn und hinten.

## 7. Einbindung in Szene und Scripts

- Ein Layout ist eine Datei im Projekt (`.kui`, JSON), z. B. `Assets/UI/HUD.kui`.
- Ein Objekt in der Szene bekommt die Komponente **UI-Layout** mit Datei, „beim Start
  sichtbar“, Reihenfolge und „ist ein Menü“.
- Eine Szene kann mehrere Layouts haben (ein Objekt pro Layout), und dieselbe Datei
  kann in mehreren Szenen stehen.
- **Menü** heißt: Mauszeiger sichtbar, Eingaben gehen an die UI statt ans Spiel.
  Ein HUD nimmt keine Eingaben an.
- Knöpfe funktionieren auch bei angehaltener Zeit, sonst wäre ein Pausenmenü tot.
- Bedienung mit Maus, Tastatur (Tab, Pfeile, Enter) und Steuerkreuz des Gamepads.

Ein Knopf schickt ein Event mit frei wählbarem Namen an die Scripts des Objekts, an
dem das Layout hängt.

**Werte aus Scripts lesen und schreiben** (Vorgabe des Nutzers). Jeder Wert, den
Scripts setzen können, lässt sich auch lesen:

| Wert | Schreiben | Lesen |
|---|---|---|
| Text, auch Inhalt eines Textfelds | `SetUiText` | `GetUiText` |
| Zahl (Balken, Regler) | `SetUiValue` | `GetUiValue` |
| sichtbar | `SetUiVisible` | `GetUiVisible` |
| Farbe, Verlauf, Deckkraft | `SetUiColor`, `SetUiOpacity` | `GetUiColor`, `GetUiOpacity` |
| Abstand und Größe | `SetUiOffset`, `SetUiSize` | `GetUiOffset`, `GetUiSize` |
| gesperrt, Häkchen | `SetUiEnabled`, `SetUiChecked` | `GetUiEnabled`, `GetUiChecked` |

Namen vorläufig, zum Beispiel:

    ctx.SetUiText("Punkte", "12");
    ctx.SetUiValue("Leben", ctx.GetUiValue("Leben") - 0.1f);
    std::string name = ctx.GetUiText("Spielername");

    void OnEvent(ctx, event) { if (event.name == "Weiter") ... }

- Angesprochen wird ein Element über seinen Namen, bei gleichen Namen über den Weg
  („Leben/Balken“). Ohne weitere Angabe gilt das Layout am eigenen Objekt, sonst wird
  das Objekt mitgegeben, an dem das Layout hängt.
- Änderungen gelten nur für das laufende Spiel. Die `.kui`-Datei bleibt unverändert,
  nach Stop und beim Neuladen der Szene gelten wieder die Werte aus der Datei.
- Jedes Objekt hat eigene Werte, auch wenn zwei dieselbe Datei benutzen. Heute teilen
  sie sich das geladene Layout (`UiSystem`), das wird in Schritt 3 pro Objekt getrennt.
- Ein geschriebener Wert ist sofort lesbar, noch im selben Frame.
- Ein unbekannter Name meldet einmal eine Warnung in der Konsole.

`DrawScreenText` bleibt unverändert, bestehende Scripts laufen weiter.

## 8. Steuerung über MCP

Alles, was der UI-Editor kann, geht auch über MCP. So kann Claude oder der
KI-Assistent im Editor ein Menü auf Zuruf bauen und das Ergebnis selbst ansehen.
Vorbild sind die Werkzeuge für Animation-Controller (Namen vorläufig):

| Werkzeug | Aufgabe |
|---|---|
| `ui_get` | Layout lesen: Elemente, Werte und die berechneten Rechtecke für eine gewählte Auflösung |
| `ui_edit` | Layout anlegen und öffnen; Elemente anlegen, ändern, löschen, umhängen, sortieren; ausrichten, verteilen, gleiche Größe; speichern |
| `ui_preview` | Bild des Layouts in einer gewählten Auflösung, auch mehrere nacheinander |
| `ui_input` | in Play auf ein Element klicken, Text eingeben, Fokus bewegen, um Menüs zu prüfen |

- `ui_edit` benutzt dieselben Befehle wie die Knöpfe im Fenster. Jede Änderung ist ein
  Schritt im Rückgängig-Verlauf, und der Nutzer sieht sie sofort.
- Es gilt die vorhandene Freigabe für Änderungen. Ohne sie kann MCP nur lesen.
- `ui_get` meldet Probleme gleich mit: Text zu klein, Text abgeschnitten, Element
  außerhalb des Bildschirms, Knöpfe überlappen sich.
- Die Komponente „UI-Layout“ ist über die vorhandenen Werkzeuge
  (`component_add`, `entity_set`) erreichbar, Fonts und Layouts über `asset_list`.
- Jedes Werkzeug entsteht zusammen mit seiner Funktion und wird in `doc/MCP.md`
  eingetragen.

## 9. Aufbau im Code

- `addons/ui`, nach dem Muster der Partikel geteilt: `engine_ui_data` (Elemente,
  Datei, Layout-Berechnung, Eingabe-Logik, ohne GPU testbar) und `engine_ui`
  (Zeichnen), abschaltbar über CMake.
- Schriften: `addons/text` wird erweitert und von der UI benutzt, keine zweite
  Schriftlogik.
- Editor-Fenster in `addons/editor`, wie die anderen Fenster.
- Ablauf: `GameSimulation::RunFrame` ruft die UI auf, damit Play und fertiges Spiel
  gleich laufen. Eingabe vor den Scripts, Layout und Zeichnen danach.
- Play im Editor: Die UI wird in das Bild des Game-Reiters gezeichnet. Der UI-Pass
  ist im Editor von ImGui belegt, deshalb braucht es dort einen eigenen Zeichenschritt
  in das Ziel des Game-Reiters. **Das wird in Schritt 1 als Erstes geklärt.**
- Mausposition: im Editor vom Fenster auf den Game-Reiter umgerechnet.
- `.kui` in die Referenzverfolgung beim Verschieben und Umbenennen aufnehmen, ebenso
  in den Export. Script-Schnittstelle: neue ABI-Version, Scripts einmal neu bauen.

## Schritte

Nach jedem Schritt prüft der Nutzer, erst dann geht es weiter.

1. **Grundlage:** Addon, Datei, Anker, Größe, Fläche und Text mit Fonts, Verläufen und
   vier Eckfarben. Anzeige in Play und im fertigen Spiel mit einem Beispiel-HUD.
   MCP: `ui_get`, `ui_preview`.
   *Abnahme:* Das HUD sieht bei 720p, 1080p, 4K und Ultrawide gleich aus, Text ist
   überall scharf, Play und Spiel stimmen überein.
2. **UI-Editor:** Fenster, Raster, Einrasten, Ausrichten, Größe ziehen, Vorschau,
   Rückgängig, Inspector.
   MCP: `ui_edit`.
   *Abnahme:* Der Nutzer baut das Beispiel-HUD ohne Hilfe nach. Claude baut es über
   MCP nach, mit gleichem Ergebnis.
3. **Menüs:** Bild, Balken, Knopf, Maus, Tastatur, Gamepad, Events, Script-Funktionen
   zum Lesen und Schreiben der Werte.
   MCP: `ui_input` für Klick und Fokus.
   *Abnahme:* Hauptmenü und Pausenmenü funktionieren im Testraum. Ein Script liest und
   ändert Punkte und Lebensbalken.
4. **Texteingabe:** Zeichen-Eingabe und Textfeld. MCP: `ui_input` für Text.
   *Abnahme:* Ein Name mit Umlauten lässt sich eingeben, ohne dass die Figur läuft.
5. **Ausbau nach Bedarf:** Stapel, Regler, Listen, Scrollen, Animationen
   (Einblenden), UI-Größe für Spieler, Texte in mehreren Sprachen.

Schritt 1 und 2 gehören zusammen: Erst mit dem Editor ist die UI für den Nutzer
brauchbar.

Nicht geplant: UI in der 3D-Welt (z. B. Bildschirm an einer Wand).

## Schritt 4 im Detail: Texteingabe (Plan vom 2026-12-11)

**Ausgangslage:** Die Plattform liefert nur Tasten (`Key`), keine Zeichen. Windows
erzeugt `WM_CHAR` schon (die Nachrichtenschleife ruft `TranslateMessage`), die
Engine wirft es aber weg. Ein offenes Menü (`UiMenuControl`) nimmt schon heute alle
Eingaben, das Spiel bekommt dann nichts. Ein Textfeld in einem Menü erfüllt die
Abnahme „Figur läuft nicht“ also von selbst.

**1. Plattform (`IInput`)**
- `TypedText()`: die in diesem Bild getippten Zeichen als UTF-8, aus `WM_CHAR`
  (UTF-16, auch Paare für Zeichen außerhalb der BMP). Steuerzeichen fallen weg.
  Tastaturlayout, AltGr und tote Tasten (^, ´) macht Windows richtig.
- `KeyPresses(key)`: wie oft eine Taste in diesem Bild ausgelöst hat, mit
  Tastenwiederholung. Damit löscht gehaltenes Rücktaste weiter.
- `ClipboardText()` / `SetClipboardText()` für Kopieren und Einfügen.
- Umgesetzt in `StandardInput`/`Win32Input`, GLFW bekommt die Zeichen auch. Die
  Sicht des Spiels (`GameInputView`) gibt bei offenem Menü keinen Text weiter.

**2. Element „Textfeld“ (`textField` in `.kui`)**
- Wie ein Knopf: Fläche, Zustände (normal, gewählt, gedrückt, gesperrt), Ereignis.
  Der Inhalt ist `text.text`, so lesen und schreiben Scripts ihn mit
  `GetUiText`/`SetUiText` wie bisher.
- Eigene Werte unter `textField`: Platzhalter und seine Farbe, Höchstlänge in
  Zeichen, Passwort (zeigt •), nur Zahlen, Farbe von Cursor und Auswahl.
- Immer eine Zeile. Was nicht passt, wird am Rand abgeschnitten und rollt mit dem
  Cursor mit.

**3. Bedienung im Menü**
- Gewählt wird das Feld wie ein Knopf: Maus, Tab, Pfeil hoch/runter, Gamepad.
  Ist es gewählt, gehen Zeichen hinein.
- Cursor: Pfeil links/rechts, Pos1, Ende, Klick an eine Stelle.
- Auswahl: Umschalt mit Pfeilen/Pos1/Ende, Maus ziehen, Strg+A.
- Rücktaste, Entf, Strg+C, Strg+X, Strg+V.
- Enter schickt das Ereignis des Feldes an die Scripts (wie ein Knopf), Escape
  wie bisher das Abbrechen-Ereignis des Menüs.
- Der Cursor blinkt.

**4. Scripts:** `FocusUi("Name")` wählt ein Feld (oder einen Knopf), damit man nach
dem Öffnen sofort tippen kann. `SetUiEnabled` gilt auch für Textfelder. Script-ABI 15.

**5. Editor:** Textfeld in der Elementliste des UI-Fensters, eigener Abschnitt im
Inspector, Übersetzungen.

**6. MCP:** `ui_input` mit `text` tippt in das gewählte Feld, `key` für Rücktaste,
Entf, Pfeile, Pos1, Ende. `ui_get` zeigt Textfelder. Eintrag in `doc/MCP.md`.

**7. Tests und Beispiel:** Tests für Zeichen-Eingabe, Cursor, Auswahl, Höchstlänge,
Zahlen, Passwort, Rollen und dafür, dass das Spiel nichts bekommt. Ein Beispiel
`name_entry.kui` mit Script in `assets/examples/`.

**Abnahme:** In Play einen Namen mit Umlauten eingeben, die Figur bleibt stehen,
Enter übergibt den Namen an ein Script.

**Nicht in Schritt 4:** mehrzeilige Felder, Eingabemethoden für Chinesisch/Japanisch
(IME), Bildschirmtastatur für das Gamepad, Rückgängig im Feld.

## Risiken

- **Der Editor ist der größte Teil.** Auswahl, Griffe, Einrasten und Rückgängig machen
  mehr Arbeit als das Zeichnen. Deshalb bleibt Schritt 2 bei zwei Elementarten.
- **Viele Schriftgrößen** belegen Speicher. Unbenutzte Größen werden verworfen.
- **Kosten pro Bild** sollten klein sein, weil Elemente zusammengefasst gezeichnet
  werden. Gemessen wird in Schritt 1.

## Offene Fragen

1. **Escape im Editor:** Heute verlässt Escape das Spielbild. Für ein Pausenmenü
   sollte Escape ans Spiel gehen und z. B. Umschalt+Escape das Spielbild verlassen.
   Entschieden am 2026-12-08: In Play geht Escape ans Spiel wie im fertigen Spiel,
   Umschalt+Escape beendet Play wie der Stop-Knopf.
2. **Standardschrift:** Welche soll mitgeliefert werden? Zu klären vor Schritt 1.
