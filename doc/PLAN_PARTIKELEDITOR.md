# Plan: Partikeleditor

Stand: 2026-12-12, nur Plan. Gebaut wird erst nach Freigabe, Schritt für Schritt.

## Ziel

Ein eigenes Editorfenster für Partikeleffekte, so wie der UI-Editor für `.kui`:
Effekt öffnen, live ansehen, Werte ändern, abspielen und vor-/zurückspulen,
speichern. Alles soll auch über MCP gehen.

## Ausgangslage im Code

- **Daten:** `ParticleEmitterComponent` (addons/particles/ParticleComponents.hpp)
  hält alle Werte. Ein Effekt ist ein **Prefab** mit einer Wurzel und Emittern als
  Kinder. Scripts starten ihn mit `SpawnEffect(prefab, pos)`.
- **Bearbeiten heute:** Prefab-Modus (`EnterPrefabMode`) in der Szenenansicht,
  Werte über die Emitter-Karte im Inspector (EditorUIInspector.cpp, ab ca. Zeile 4200,
  mit Flipbook, Bildbereichen und Clips). Vorschau läuft nur, solange der Emitter
  ausgewählt ist. Es gibt keine Zeitleiste, kein Neustarten per Knopf und keine
  MCP-Werkzeuge für Partikel.
- **Simulation:** `ParticleSystem` hat einen festen Zufallsstartwert (`seed`). Eine
  eigene Instanz für die Vorschau läuft deshalb bei gleichem Startwert und festem
  Zeitschritt immer gleich ab. Damit geht Spulen: von 0 bis zur Zielzeit neu rechnen.
- **Vorbilder im Editor:** UI-Fenster (Tab pro Datei, Liste links, Werte im normalen
  Inspector, Undo, MCP `ui_get`/`ui_edit`/`ui_preview`) und Animationsfenster
  (eigene 3D-Vorschau an einer versteckten Kopie, eigene Kamera, Raster).

## Was bleibt, wie es ist

- **Kein neues Dateiformat.** Ein Effekt bleibt ein `.prefab`. `SpawnEffect`, Szenen,
  Live-Link der Prefab-Instanzen und Scripts ändern sich nicht.
- **Werte nur an einer Stelle:** Die vorhandene Emitter-Karte im Inspector. Das Fenster
  bekommt keine zweite Werte-Oberfläche.
- Der Prefab-Modus bleibt bestehen (für Prefabs allgemein).

## Das Fenster

```
+-- Partikeleditor -------------------------------------------------------------+
| [Feuer.prefab] [Explosion.prefab*]                                             |
+-----------------+--------------------------------------------------------------+
| Emitter         |                                                              |
|  Feuer (Wurzel) |                  3D-Vorschau                                 |
|   Flammen       |        (eigene Kamera, Boden-Raster, Hintergrund)            |
|   Funken    [x] |        Spawn-Form als Gizmo, Versatz per Gizmo               |
|   Rauch         |                                                              |
|  [+] [Vorlage]  |                                                              |
+-----------------+--------------------------------------------------------------+
| [>] [||] [Neu]  0.00 ======o======================= 3.00 s   Tempo 1x  [Loop] |
| Partikel: 412 / 2000   Emitter: 3   CPU 0.21 ms                                |
+--------------------------------------------------------------------------------+
```

- **Öffnen:** Doppelklick auf ein Partikel-Prefab im Asset-Browser (das Badge
  „Partikel“ gibt es schon), Knopf „Im Partikeleditor öffnen“ auf der Emitter-Karte,
  „Neu → Partikeleffekt“ im Asset-Browser. Ein Tab pro Effekt, `*` = ungespeichert.
- **Emitter-Liste links:** die Kinder des Effekts, flach wie in der Hierarchie.
  Klick wählt aus, die Werte erscheinen im Inspector. Häkchen blendet einen Emitter
  nur in der Vorschau aus (wird nicht gespeichert). Hinzufügen, Duplizieren,
  Löschen, Umbenennen, Reihenfolge per Ziehen.
- **Vorschau:** versteckte Kopie wie im Animationsfenster, eigene `ParticleSystem`-
  Instanz mit festem Startwert. Kamera wie im Szenen-Viewport (Orbit, Zoom auf
  Effekt). Hintergrund wählbar: dunkel, hell, Himmel der Szene.
- **Wiedergabe:** Abspielen, Pause, Neu starten, Zeitleiste zum Ziehen (springt
  durch Neurechnen ab 0), Tempo (0.1x bis 2x), Schleife. Bei Effekten ohne Schleife
  endet die Leiste an der längsten Emitter-Dauer plus Lebensdauer.
- **Anzeige:** lebende Partikel / Maximum, Anzahl Emitter, CPU-Zeit der Vorschau.
- **Speichern:** Strg+S speichert das Prefab, danach greift der vorhandene Live-Link
  für alle Instanzen in der Szene. Jede Änderung ist ein Undo-Schritt.

## Schritte

1. **Fenster, Vorschau, Wiedergabe.** Tabs, Emitter-Liste (nur Auswahl), 3D-Vorschau,
   Wiedergabeleiste mit Spulen, Werte über die vorhandene Inspector-Karte, Undo,
   Speichern. Test: Effekt öffnen, Wert ändern, spulen, speichern, Instanz in der
   Szene ändert sich mit.
2. **Effekt aufbauen.** Emitter hinzufügen/duplizieren/löschen/umbenennen/umordnen,
   Versatz und Drehung per Gizmo in der Vorschau, Vorlagen beim Anlegen (Feuer,
   Rauch, Funken, Explosion, Regen). Ausblenden einzelner Emitter in der Vorschau.
3. **MCP.** `particle_get` (Effekt als JSON), `particle_edit` (Werte und Emitter
   ändern, ein Undo-Schritt), `particle_preview` (Bild der Vorschau zu Zeitpunkt t).
   Eintrag in doc/MCP.md.
4. **Kurven.** Größe, Farbe/Alpha und Geschwindigkeit über die
   Lebensdauer als Kurve bzw. Farbverlauf statt nur Start/Ende. Ändert Komponente,
   Simulation und Serialisierung; alte Prefabs werden beim Laden in eine
   Zwei-Punkt-Kurve umgewandelt, das Bild bleibt gleich.

Nach jedem Schritt halte ich an, du prüfst.

### Stand

- **Schritt 1** gebaut (2026-12-12): Fenster, Vorschau, Zeitleiste, Inspector-Karte,
  Undo, Speichern; MCP `particle_preview` vorgezogen (für eigene Prüfung).
- **Schritt 2** gebaut (2026-12-12): Liste mit Hinzufügen (leer oder aus Vorlage),
  Duplizieren (Strg+D), Löschen (Entf), Umbenennen (F2 / Doppelklick), Umordnen per
  Ziehen, Auge zum Ausblenden in der Vorschau; Klick in der Vorschau wählt einen
  Emitter; Verschiebe-/Drehgizmo des Editors in der Vorschau (Versatz und Drehung
  landen im Prefab). Neu → Partikeleffekt bietet Leer, Feuer, Rauch, Funken,
  Explosion, Regen. Jede Änderung ist ein Undo-Schritt.
- **Schritt 3** gebaut (2026-12-12): MCP `particle_get` (Effekt mit Objekten und
  Emitterwerten im Dateiformat), `particle_edit` (add/set/rename/duplicate/remove/
  move/select/hide, ein Undo-Schritt pro Aufruf, bei Fehler keine Änderung,
  `create` aus Vorlage, `save`), `particle_preview`; in doc/MCP.md beschrieben.
- **Schritt 4** gebaut (2026-12-12): `sizeOverLifetime`, `colorOverLifetime`
  (sRGB + Alpha), `speedOverLifetime` (Faktor auf die Strecke) als Punktlisten,
  linear dazwischen. Alte Dateien (start/end) laden als zwei Punkte, das Bild
  bleibt gleich. Emitter-Karte: Kurvengrafik bzw. Farbverlauf-Balken, Klick
  setzt/zieht, Rechtsklick löscht, Zeile „Punkt“ mit genauen Werten.
- **Schritt 5** gebaut (2026-12-24): Drehung, Strecken, Zufall für Größe und Farbe,
  Mitbewegen, weiche Kanten, Licht, Blend-Modes Vormultipliziert und Multiplizieren,
  Material pro Emitter mit Graph-Nodes und eigenem Shader; Dauer-Effekte laufen in
  der Vorschau am Ende der Zeitleiste weiter. Siehe doc/PARTICLE_MATERIALS.md.

## Risiken

- Spulen rechnet ab 0 neu. Bei großen Effekten (viele tausend Partikel, lange
  Dauer) kann das ruckeln. Abhilfe ohne Bildänderung: Zwischenstände jede Sekunde
  merken und ab dem nächsten neu rechnen.
- Zweite Ansicht kostet GPU (wie UI- und Animationsfenster): Vorschau nur
  zeichnen, wenn das Fenster sichtbar ist.
- Der frühere eigene Partikeleditor (2026-10-31) wurde verworfen, weil er eine
  eigene Schichtenliste neben der Hierarchie hatte. Siehe offene Frage 1.

## Entschieden (2026-12-12)

1. **Emitter-Liste im Fenster** wie beim UI-Editor: die Kinder des Prefabs, keine
   eigenen Schichten oder Bäume, Werte im Inspector.
2. **Kurven gehören fest dazu** (Schritt 4).
3. **Vorlagen:** zuerst Feuer, Rauch, Funken, Explosion, Regen; später mehr.
4. Animierte Objekte, Licht und Ton im Effekt: noch nicht.
