# Editor workflows / Editor-Arbeitsabläufe

## Material

Drag a .mat onto a triangle in the Scene view. Hover changes only the draw list.
Release to assign its zero-based submesh slot, hold Shift for the whole object or press Esc to cancel.
Hierarchy drops replace the whole object. MCP material_assign accepts an optional integer slot.
All targets must have that slot. Undo restores local overrides.

Eine .mat auf ein Dreieck in der Szenenansicht ziehen. Nur die Zeichnung ändert sich während
der Vorschau. Loslassen belegt den getroffenen Slot (ab 0), Umschalt das ganze Objekt.
Esc bricht ab. Die Hierarchie ersetzt alle Slots. MCP material_assign unterstützt slot.
Rückgängig stellt lokale Änderungen wieder her.

## Assets

Right-click an asset and choose Find references / dependencies. The scan starts from
scene JSON, .kscene files and live components. Missing and possibly unused paths are
hints. C++ and dynamic paths cannot be resolved reliably. Select a replacement of
the same extension to preview the direct writes. A changed file invalidates the plan.
Open controller and layout editors can block writes. Save and close them first.
Material edits stay dirty. Undo restores the previous bytes, including pre-existing
references to the destination.

Im Kontextmenü eines Assets öffnet Verwendungen / Abhängigkeiten suchen die Analyse.
JSON-Szenen, .kscene und aktive Komponenten sind die Ausgangspunkte. Fehlende und
ungenutzte Pfade sind Hinweise. Dynamische C++-Pfade bleiben unsicher. Ein Ersatz mit
gleicher Endung zeigt die betroffenen Dateien vor dem Schreiben. Bei Konflikten offene
Editoren speichern und schließen und die Suche aktualisieren. Ungespeicherte
Materialänderungen bleiben erhalten. Rückgängig stellt die ursprünglichen Dateien wieder her.
