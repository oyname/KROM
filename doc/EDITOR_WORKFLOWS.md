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
