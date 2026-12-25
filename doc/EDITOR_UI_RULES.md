# Editor-UI-Regeln

Gilt für den Inspector und alle Editor-Fenster. Ziel: Jeder sieht auf einen Blick,
was los ist, was zu tun ist und was man einstellen kann. Gleiche Dinge sehen
überall gleich aus und stehen an derselben Stelle.

## 1. Aufbau eines Abschnitts

Ein Abschnitt beantwortet von oben nach unten drei Fragen:

1. **Was ist los?** Eine Statuszeile ganz oben, wenn der Abschnitt einen Zustand
   hat (z. B. „Veraltet: Szene seit dem Backen geändert“). Farbe nur für den
   Status: Orange = es fehlt etwas, Grün = in Ordnung, Blau = läuft gerade.
2. **Was muss ich tun?** Die nötige Aktion steht direkt unter dem Status, als
   normaler Button mit Klartext über die volle Breite („Probe backen“). Eine
   Sperre für diese Aktion („Backen sperren“) steht direkt darüber, nicht in
   „Erweitert“. Ist eine Aktion gerade nicht möglich, ist der Button
   ausgegraut und der Tooltip sagt, warum und wie man sie freischaltet.
3. **Was kann ich einstellen?** Danach die Felder, wichtigste zuerst.
   Selten gebrauchte oder doppelte Felder kommen in einen eingeklappten
   Unterbereich „Erweitert“.

## 2. Raster

- Jedes Feld ist eine Zeile: Label links in der gemeinsamen Label-Spalte,
  Wert rechts. Immer über `value_ui::` (nie direkt `ImGui::Checkbox`,
  `ImGui::InputInt` usw. mit sichtbarem Label: das setzt das Label rechts
  neben den Wert).
- Zeilen sind durch eine feine Linie getrennt. Der Abschnittskopf ist ein
  Balken über die volle Breite.
- Werte stehen linksbündig.
- Zahlen mit Bereich sind Ziehfelder wie alle anderen Zahlen, keine Slider
  mit Griff (`value_ui::SliderFloat` zeichnet ein Ziehfeld mit Bereich).
- Eine Funktion, die man abschalten kann (Bloom, SSR, GI …), hat ihre
  Checkbox im Abschnittskopf (`card::BeginToggle`). Ist sie aus, bleibt der
  Abschnitt zu; keine eigene Zeile „Aktiviert“.

## 3. Checkboxen

- Immer eine Rasterzeile: Label links, Box in der Wertespalte. Nie „☑ Text“.
  Das gilt auch im Kopf (Aktiv, Sichtbar, Persistent).
- Eine Größe überall: etwa Texthöhe, mittig in der Zeile. Leer mit feinem
  Rahmen, gesetzt gefüllt. Der Stil sitzt zentral in `imgui_widgets.cpp`
  (KROM-PATCH), kein Abschnitt stylt Checkboxen selbst.
- Für die Wahl zwischen Modi (Local/World, Lichttyp) keine Checkbox und keine
  Radio-Buttons, sondern ein Umschalter mit Segmenten (`value_ui::Segmented`).
- Wann Segmente, wann Dropdown – gilt für jede Auswahl im Editor:
  - **2 bis 4 Möglichkeiten mit kurzen Namen** (ein Wort oder Zahl):
    Segmente. Alles ist auf einen Blick sichtbar, ein Klick wählt.
  - **5 oder mehr Möglichkeiten, lange Namen** oder eine Liste, die wachsen
    kann (Layer, Szenen, Assets): Dropdown.
  - Kommt zu einem Segment-Umschalter ein fünfter Modus dazu, wird er zum
    Dropdown.
  - Segmente mit Icon zeigen bei Platzmangel nur das Icon, der Name steht im
    Tooltip.
- Ein Schalter, der etwas sperrt, ist eine Checkbox mit Klartext
  („Boxgröße sperren“), kein Schloss-Icon ohne Text.

### Asset-Felder

Jede Referenz auf eine Datei (Mesh, Material, Animation, Controller, Audio,
UI-Layout, Textur, Effekt) ist dasselbe Feld (`DrawAssetField`):

- Das Feld zeigt den Namen der Datei, ohne Datei gedimmt („Keine“).
- **Klick** zeigt die Datei im Asset-Browser.
- **Hineinziehen** einer passenden Datei ersetzt sie.
- **Rechts höchstens ein Icon** für die Hauptaktion: ↗ öffnet im eigenen
  Editor, + legt eine neue Datei an, wenn noch keine gesetzt ist.
- **Alles Weitere im Rechtsklick-Menü**: „Im Asset-Browser zeigen“,
  „Entfernen“, „Eigene Kopie anlegen“, Kopieren/Einfügen.
- Keine Textbuttons („Open“, „New“) und kein „x“ neben dem Feld, kein
  Textfeld für Pfade.

Objekt-Felder (Ziel eines Aim/IK, Objekt-Felder von Scripts) sehen genauso
aus (`DrawEntityField`): Klick zeigt das Objekt in der Hierarchie, ein Objekt
aus der Hierarchie hineinziehen ersetzt es, das eine Icon rechts öffnet die
Liste der Szenen-Objekte mit Suche, „Entfernen“ steht im Rechtsklick-Menü.

## 4. Buttons

### Sorten

| Sorte  | Wofür                                   | Aussehen                              | Helfer                             |
|--------|-----------------------------------------|---------------------------------------|------------------------------------|
| Primär | die eine Hauptaktion eines Panels       | volle Breite, Akzentfarbe             | `EditorActionButton(…, Primary)`   |
| Normal | Aktion in einem Abschnitt               | Zeilenhöhe, Klartext, neutral         | `EditorSectionButton`              |
| Icon   | Aktion an einer Zeile / einem Element   | quadratisch, Zeilenhöhe, ohne Rahmen, Tooltip | Icon-Button               |

### Wohin ein Button gehört: nur diese vier Stellen

| Stelle | Was dort steht | Form | Beispiel |
|--------|----------------|------|----------|
| **A. Unter der Statuszeile** | die Aktion, die der Status verlangt | Normal, volle Breite | „Probe backen“, „Zum Starrkörper“ |
| **B. Kopfzeile eines Listenelements, rechts** | Aktionen für genau dieses Element | Icons, Entfernen immer ganz rechts | Form: An Mesh anpassen, 🗑 |
| **C. Unter einem Block, volle Breite** | Aktion für den ganzen Block oder die Liste; mehrere Aktionen in einer Zeile, gleich breit | Normal, volle Breite (`width = -1`) | „+ Form hinzufügen“, „Box an Szene anpassen“ |
| **D. Ganz unten im Panel** | die Hauptaktion des Panels | Primär, volle Breite; in Dialogen rechts unten, daneben „Schließen“ | „+ Add Component“, „Übernehmen“ |

Dazu das Menü ⋮ im Abschnittskopf: Kopieren, Einfügen, Zurücksetzen, Entfernen
und seltene Befehle (z. B. „Gebackene Datei zeigen“).

### Verboten

- Ein Button allein in der Wertespalte ohne Label davor (sieht aus wie ein
  verirrtes Feld).
- Ein Button nur so breit wie sein Text (außer Dialog-Fußleiste).
- `ImGui::SmallButton` (niedriger als eine Zeile) und Buttons mit „x“ als Text.
- Mehr als ein Primär-Button pro Panel, ein Primär-Button in einem Abschnitt.

### Texte auf Buttons

- Sagen, was passiert („Box an Szene anpassen“ statt „Auto Size“).
- Hinzufügen beginnt mit „+ “ („+ Form hinzufügen“), wie „+ Add Script“.
- Felder, die nur wie Buttons aussehen (Material-Name, Objekt-Referenz), sind
  Felder und behalten die Feld-Optik.

### Vorbild

Entspricht dem Muster von Unity, Unreal und Godot: Eigenschaften im Raster
(Label links, Wert rechts), Element-Aktionen als Icons in der Elementzeile,
Hinzufügen unter der Liste, Komponenten-Befehle im Kopfmenü.

## 5. Texte

- Labels kurz, Erklärungen in den Tooltip. Keine grauen Hinweis-Absätze:
  eine Erklärung zu einer Zeile ist ein ⓘ hinter dem Label
  (`value_ui::RowHint`), zu einem Abschnitt ein ⓘ hinter dem Titel
  (`card::HeaderHint`).
- Tooltips sind kurz: ein bis zwei Zeilen, höchstens etwa 110 Zeichen. Bei
  mehreren Modi eine knappe Zeile pro Modus. Sie sagen, was der Wert bewirkt,
  nicht wie es intern gerechnet wird; das gehört in `doc/`.
- Dateinamen und Pfade in den Tooltip, nicht als eigene Zeile.

## 6. Einstellungsfenster

- Links eine Seitenliste mit Icons und einem Suchfeld darüber, rechts die
  Abschnitte der Seite (wie Unity, Unreal, VS Code). Keine Tab-Leiste.
- Die Suche durchsucht alle Seiten: Es bleiben nur Abschnitte, deren Titel,
  Seite oder Zeilen-Labels passen; Treffer sind hervorgehoben.
- Projekt-Einstellungen gelten erst mit „Übernehmen“. Editor-Einstellungen
  gelten und speichern sofort, ohne Button.
