# Plan: 2D in KROM (Sprites, 2D-Kollision, 2D-Editor)

Stand: 2026-12-25, auf `main` nach `683e80d` (Merge #176), Arbeitszweig `feat/2d`.
Jede Sitzung liest diese Datei zuerst und trägt am Ende ein, was erledigt ist, was
offen bleibt und was vom Plan abweicht.

## Ziel

KROM kann 2D-Spiele bauen, so wie es mit Godot oder Unity geht: Sprites, Sprite-Sheets
mit Animation, 2D-Kollision, eigene 2D-Editorfenster und einfache Befehle im
`Krom::`-Wrapper. Vorbild für Begriffe und API ist die alte eigene Engine giDX2D
(DirectDraw 7, <https://github.com/oyname/giDX2D>), von der Ideen übernommen werden,
nicht der Code.

## Rahmen (Entscheidungen vom 2026-12-25)

- **Nur Addons, der Kern bleibt sauber.** Nichts in `include/` und `src/` hängt von 2D ab.
  Ortho-Kamera, ECS, Assets und Serialisierung reichen dafür aus.
- **Ohne 2D startbar.** CMake-Option `KROM_WITH_2D` (Standard ON). Ist sie aus, wird
  kein 2D-Code gebaut, und Editor wie Runtime starten normal.
- **Eine Physik-Engine.** Die eigene schlanke 2D-Kollision (Rechteck, Kreis, Polygon,
  pixelgenau) übernimmt die Treffer-Abfragen. Echte Physik (Gravitation, Abprallen,
  Joints) läuft über das vorhandene **Jolt**, beschränkt auf die XY-Ebene. **Kein Box2D.**
- **Editor-Design ist wichtig.** Die 2D-Fenster sehen aus wie der Partikel- und der
  Animations-Editor und halten sich an `doc/EDITOR_UI_RULES.md` (Raster, `value_ui::`,
  `DrawAssetField`, Lokalisierung DE/EN).
- **Wrapper.** `include/krom.h` bekommt 2D-Befehle im giDX-Stil.
- Backends: DX11 und Vulkan. OpenGL ist eingefroren und muss nur weiter bauen.

## Was aus giDX2D übernommen wird

| giDX2D | In KROM |
|---|---|
| `loadanimimage(w, h, frame)`, `frame`/`reihe` (Sheet im Raster) | Sprite-Sheet-Asset: Zellgröße, Frame-Anzahl, Spalten |
| `drawanimimage(frame)` | `SpriteAnimatorComponent` mit Clips (fps, Loop) |
| `drawrect(sx, sy, w, h)` | Sprite mit Quell-Rechteck (UV-Rect) |
| Colorkey (r, g, b) | Alpha aus PNG. Der Import kann einen Colorkey in Alpha umwandeln (alte BMPs). |
| `BuildMask` + `Collision()` | Alpha-Maske pro Frame, Abfrage pixelgenau |
| `CollisionRect` | AABB-Test der 2D-Kollision |
| `GXADD` | Blend-Modus Additiv |
| `cls`/`drawimage`/`flip`, direkter Modus | optionaler direkter Modus `Krom::DrawImage` neben den Entities |
| Snake, DetriZ, THB | Testspiele für den Abschluss |

## Befunde im aktuellen Code

| Thema | Stand | Folge für den Plan |
|---|---|---|
| Ortho-Kamera | `addons/camera/CameraComponents.hpp`: `ProjectionType::Orthographic`, `orthoSize` (halbe Höhe). `CameraViewBuilder.cpp:107` baut `OrthoRH`. | Reicht für 2D. Pixels-per-Unit kommt als Projekt-/Kameraeinstellung dazu, nicht in den Kern. |
| 2D-Quads | `addons/ui/UiDrawList.hpp` batcht Quads mit Bildern im Screen-Space; `UiRenderer.cpp` (418 Zeilen) zeichnet sie. | Vorlage für den Sprite-Batcher; die Sprites brauchen aber Welt-Koordinaten, Tiefe und Sortierung, also einen eigenen Pass. |
| Partikel-Aufteilung | `addons/particles`: `engine_particles_data` (Komponenten, Serialisierung, CPU) und `engine_particles` (GPU, nur mit `KROM_WITH_PARTICLES`). | Gleiches Muster: `engine_sprite2d_data` und `engine_sprite2d`. |
| **Editor hängt fest an Partikeln** | `EditorFeature.hpp` inkludiert `ParticleComponents.hpp`; `EditorUI.cpp:1763` ruft `DrawParticleWindow`; `CMakeLists.txt:38` bricht ab ohne `KROM_WITH_PARTICLES`. | Für 2D **nicht wiederholen**: Erweiterungs-Schnittstelle im Editor (Schritt 1). |
| Inspector-Abschnitte | `EditorUIInspector.cpp:6278`: festes `std::array<SectionDrawer, 21>` mit fester `order`. | Die Schnittstelle muss weitere Abschnitte von außen anhängen können, ohne dieses Array anzufassen. |
| Komponenten-Registrierung | `KromEditorApp.cpp:2380ff` ruft `Register…Components`; Wrapper über `internal::RegisterEngineComponents` (`KromWrapper.cpp:560`). Serialisierung: `Register…SerializationHandlers` (`KromEditorApp.cpp:6272`, `:8006`). | 2D meldet sich an denselben Stellen an, eingeklammert mit `KROM_WITH_2D`. Besser: eine Funktion `Register2DAddon(...)`, damit es nur eine Stelle gibt. |
| **Unbekannte Komponenten beim Laden** | `SceneSerializer.cpp:733`: ohne Handler `continue`, die Daten sind danach weg. | Ein Editor ohne 2D würde beim Speichern die 2D-Daten einer Szene löschen. Unbekannte Komponenten müssen als rohes JSON erhalten bleiben und wieder geschrieben werden (Schritt 1). |
| Jolt-Freiheitsgrade | `PhysicsWorld.cpp:1210`: `EAllowedDOFs` schon für das Sperren von Rotationen genutzt. | 2D-Körper = `Plane2D` (TranslationX/Y + RotationZ). Kleine Änderung im vorhandenen Addon. |
| Collider im Kern | `include/ecs/Components.hpp:146`: `ColliderShape` Box/Sphere/Capsule (3D). | 2D-Collider bekommen eine **eigene** Komponente im 2D-Addon; der Kern-Collider bleibt unverändert. |
| Wrapper-Stil | `include/krom.h` nutzt `LPENTITY`, `LoadMesh`, `LoadTexture` (Blitz/giDX-Stil). | 2D-Befehle passen direkt dazu (`LPSPRITE`, `LoadAnimSprite` …). |

## Aufbau

```
addons/sprite2d/        engine_sprite2d_data   Komponenten, Sheet-Asset, Animation,
                                               2D-Kollision, Serialisierung (ohne GPU)
                        engine_sprite2d        Sprite-Pass (Batching, Sortierung, Blend)
addons/editor2d/        engine_editor2d        Sprite-Editor, 2D-Animations-Editor,
                                               2D-Viewport-Werkzeuge, Inspector-Karten
addons/physics/         (vorhanden)            + Rigidbody2D über Jolt Plane2D
```

### Komponenten (Entwurf)

- `SpriteComponent`: Sheet/Textur, Frame oder UV-Rect, Farbe (sRGB + Alpha), Pivot,
  Flip X/Y, Blend (Alpha, Additiv, Multiplizieren), Sorting-Layer, Order in Layer.
- `SpriteAnimatorComponent`: Clip-Liste (erster/letzter Frame, fps, Loop), aktueller
  Clip, Zeit, Geschwindigkeit, Events am Frame.
- `Collider2DComponent`: Liste von Formen (Rechteck, Kreis, Polygon konvex, Pixelmaske),
  Offset, Trigger ja/nein, Layer/Maske.
- `Rigidbody2DComponent` (im Physics-Addon): statisch / kinematisch / dynamisch,
  Gravitation-Faktor, Rotation sperren.

### Sprite-Sheet-Asset (`.sprite`, JSON)

Bildpfad, Zellgröße, Frame-Anzahl, Spalten, Pivot pro Frame, Pixels-per-Unit,
optional Colorkey, Collider-Form pro Frame (Rechteck, Kreis, Polygon, automatisch aus
Alpha). Alpha-Masken werden beim Laden aus dem Bild erzeugt, nicht gespeichert.

### 2D-Kollision (eigene, ohne Physik-Engine)

- Breitphase: Gitter oder sortierte AABBs pro Frame.
- Schmalphase: AABB/AABB, Kreis/Kreis, Kreis/AABB, Polygon per SAT, Pixelmaske/Pixelmaske
  wie giDX2D (nur im Überlappungsrechteck), Pixelmaske gegen andere Formen über deren
  Rasterung.
- Berücksichtigt Position, Rotation um Z, Skalierung und Flip.
- Ergebnis: Abfragen (`Overlap`, `Raycast`, `QueryPoint`) und Enter/Stay/Exit-Events
  für Scripts.

### Wrapper-Befehle (Entwurf)

```cpp
LPSPRITE LoadSprite(const char* path);
LPSPRITE LoadAnimSprite(const char* path, int frameWidth, int frameHeight, int frames);
LPENTITY CreateSprite(LPSPRITE sprite, float x, float y);
void     SpriteFrame(LPENTITY e, int frame);
void     SpritePlay(LPENTITY e, const char* clip);
void     SpriteBlend(LPENTITY e, int blend);   // BLEND_ALPHA, BLEND_ADD, BLEND_MULTIPLY
void     SpriteFlip(LPENTITY e, bool x, bool y);
void     SpriteOrder(LPENTITY e, int layer, int order);
bool     SpriteOverlap(LPENTITY a, LPENTITY b);   // Formen
bool     SpriteCollide(LPENTITY a, LPENTITY b);   // pixelgenau
void     DrawImage(LPSPRITE sprite, float x, float y, int frame = 0);   // direkter Modus
LPENTITY Create2DCamera(int virtualWidth, int virtualHeight, int stretch = STRETCH_FIT);
```

Ohne `KROM_WITH_2D` fehlen die Befehle in `krom.h` (eigener Header `krom2d.h`, der nur
mit 2D eingebunden wird), damit ein Fehler schon beim Übersetzen auffällt.

**Aufteilung des Wrappers (entschieden 2026-12-25):** `KromWrapper.cpp` (heute 1788 Zeilen)
bekommt keinen 2D-Code. 2D liegt in eigenen Dateien nach Thema, jede möglichst unter
600 Zeilen, gebaut nur mit `KROM_WITH_2D`:

| Datei | Inhalt |
|---|---|
| `include/krom2d.h` | alle 2D-Befehle (nur Deklarationen) |
| `src/app/Krom2DSetup.cpp` | Registrieren der 2D-Komponenten und des Sprite-Passes, aufgerufen aus dem vorhandenen Setup über einen einzigen Haken |
| `src/app/Krom2DSprites.cpp` | `LoadSprite`, `LoadAnimSprite`, `CreateSprite`, Frame, Blend, Flip, Order |
| `src/app/Krom2DAnimation.cpp` | `SpritePlay` und Clips |
| `src/app/Krom2DCollision.cpp` | `SpriteOverlap`, `SpriteCollide`, Raycast, Abfragen |
| `src/app/Krom2DCamera.cpp` | `Set2DMode`, `Set3DMode`, `Is2DMode`, virtuelle Auflösung, Maus in virtuellen Pixeln |
| `src/app/Krom2DImmediate.cpp` | direkter Modus `DrawImage` |

Wird eine Datei zu groß, wird sie weiter geteilt, statt zu wachsen.

## Schritte

**Regel für jeden Schritt:** Ein Schritt ist erst fertig, wenn seine Funktionen auch im
`Krom::`-Wrapper (`krom2d.h`, umgesetzt in `src/app/`) und als Script-Funktion bereitstehen
und ein Test sie aufruft. Editor-Funktionen allein reichen nicht.

1. **Editor-Erweiterungen und Erhalt unbekannter Komponenten.**
   - Schnittstelle `EditorExtension` (Fenster zeichnen, Inspector-Abschnitte, Einträge
     für „+ Add Component“, Menü „Fenster“, Viewport-Werkzeuge, Asset-Typen im Browser).
     Registrierung beim Start; der Editor kennt die Addons nicht.
   - Szene laden/speichern: unbekannte Komponenten roh erhalten.
   - Abnahme: Editor startet mit und ohne eine Test-Erweiterung; eine Szene mit
     unbekannter Komponente übersteht Laden und Speichern unverändert (Test).
   - Später kann der Partikel-Editor auf dieselbe Schnittstelle umziehen (nicht Teil
     dieses Plans).
2. **`sprite2d` Daten und Renderer.** Komponenten, Serialisierung, Sheet-Asset, Sprite-Pass
   (Batching nach Textur und Blend, Sortierung Layer → Order → Y oder Z), Wrapper-Befehle
   zum Anlegen und Zeichnen. Abnahme: Test-Szene mit vielen Sprites auf DX11 und Vulkan
   gleich, kein Flimmern an Kanten (Pixel-Snapping bei Pixel-perfect).
3. **Editor: Inspector, Sprite-Editor, 2D-Viewport.** Inspector-Karte `Sprite`,
   Sprite-Editor (Sheet schneiden, Pivot, Colorkey, Vorschau), 2D-Ansicht (Ortho, von
   vorne, Pan/Zoom statt Fliegen, Pixel-Grid, Snapping, 2D-Gizmos).
4. **Animation.** `SpriteAnimatorComponent`, 2D-Animations-Editor (Frames auf einer
   Zeitleiste, Clips, fps, Loop, Events, Vorschau), Wrapper `SpritePlay`.
5. **2D-Kollision.** Formen, Pixelmasken, Abfragen, Events; Collider-Bearbeitung im
   Sprite-Editor (Polygon von Hand und automatisch aus Alpha); Wrapper `SpriteOverlap`,
   `SpriteCollide`.
6. **Physik über Jolt.** `Rigidbody2DComponent`, `Plane2D`, 2D-Formen werden zu flachen
   Jolt-Formen (Box, Zylinder, extrudiertes konvexes Polygon). Nur wenn `KROM_WITH_PHYSICS`.
7. **Testspiele.** Snake und DetriZ aus giDX2D (`Beispiele/Snake`, `Beispiele/DetriZ`,
   Code und Grafiken des Autors) auf den Wrapper portieren; was dabei fehlt, wird hier
   nachgetragen.
8. **Ausbau.** Tilemap und Tilemap-Editor, 9-Slice, 2D-Licht (im Sprite-Shader statt eines
   eigenen Addons `light2d`, siehe Fortschritt 2026-12-26).

## Sortierung und Auflösung (entschieden 2026-12-25)

**Sortierung** wie in Unity und Godot üblich:
1. Sorting-Layer (benannt in den Projekteinstellungen, z. B. Hintergrund, Welt,
   Vordergrund, Effekte),
2. Order innerhalb des Layers,
3. optional Y-Sort, als Häkchen pro Sorting-Layer (Top-Down, isometrisch),
4. zuletzt eine feste Reihenfolge (Entity-ID), damit gleich sortierte Sprites nie
   die Reihenfolge wechseln (kein Flimmern, siehe `AGENTS.md`).

**Koordinaten im Wrapper sind Pixel einer virtuellen Auflösung.** Das Spiel legt sie fest
(z. B. 640×480), die Engine skaliert auf das echte Fenster. Modi:

| Modus | Verhalten |
|---|---|
| `STRETCH_PIXEL` | nur ganzzahlig (×2, ×3 …), Rest schwarzer Rand; für Pixel-Art |
| `STRETCH_FIT` | stufenlos, Seitenverhältnis bleibt, Balken am Rand |
| `STRETCH_EXPAND` | stufenlos, bei anderem Seitenverhältnis sieht man mehr von der Welt |

`Krom::Create2DCamera(640, 480, Krom::STRETCH_PIXEL)`. Maus und Touch rechnet der
Wrapper in virtuelle Pixel um. Im Editor stehen virtuelle Auflösung und Modus in den
Projekteinstellungen; der 2D-Viewport zeigt den Rahmen der virtuellen Fläche.

**2D und 3D gemischt (entschieden 2026-12-25).** Ein Projekt muss sich nicht für 2D oder
3D entscheiden, wie in Godot und Unity:

- Sprites sind normale Entities mit Transform. 3D-Szenen dürfen Sprites enthalten,
  2D-Szenen 3D-Modelle.
- Der Sprite-Pass testet gegen den Tiefenpuffer der 3D-Szene, damit sich Sprites und
  Meshes richtig überdecken. Sortierung (Layer, Order) gilt unter den Sprites.
- Editor: Umschalter „2D / 3D“ im Viewport. 2D = Ortho von vorne, Pan/Zoom, Pixel-Grid,
  2D-Gizmos; 3D wie bisher. Der Umschalter ändert nur die Editor-Ansicht, nie die Szene.
- Was das Spiel zeigt, bestimmt die Kamera. Umschalten zur Laufzeit im Wrapper und in
  Scripts:
  `Krom::Set2DMode(camera, 640, 480, STRETCH_PIXEL)`, `Krom::Set3DMode(camera, fovDeg)`,
  `Krom::Is2DMode(camera)`.
- Projekt-Vorlage „2D“: nur Startwerte (2D-Kamera, virtuelle Auflösung, Viewport in 2D).

**Licht:** Sprites bleiben vorerst unbeleuchtet. Keine Sprites mit Licht in 3D-Szenen.
2D-Licht (wie Godots `PointLight2D`/`LightOccluder2D` oder Unitys 2D Lights) kommt
später als eigenes Addon `light2d`. Damit es ohne Umbau passt, gilt schon jetzt:

- Der Sprite-Shader und das Sheet-Asset haben einen Platz für eine optionale
  **Normal-Map** (gleiches Raster wie das Bild). Er bleibt unbenutzt, bis `light2d` kommt.
- Der Sprite-Pass ist so getrennt, dass `light2d` vor dem Zeichnen eine **Lichttextur**
  einschieben kann, die die Sprites multipliziert. Ohne `light2d` ist diese Textur weiß
  und kostet nichts (kein eigener Pass, kein Sampling über eine Shader-Variante).
- Jeder Sorting-Layer bekommt das Feld **„wird beleuchtet“** (Standard an). Hintergrund
  und UI lassen sich so später ausnehmen.
- Polygone der 2D-Kollision werden so gespeichert, dass `light2d` sie als
  **Schatten-Occluder** wiederverwenden kann.
- Additive Sprites (`BLEND_ADD`) bleiben das einfache „Licht“ für Retro-Spiele, wie
  `GXADD` in giDX2D.

## Fortschritt

- 2026-12-25: Plan angelegt; Sortierung, virtuelle Auflösung, „ohne Licht, aber vorbereitet“,
  2D/3D gemischt und Aufteilung des Wrappers entschieden.
- 2026-12-25, **Schritt 1 erledigt** (Branch `feat/2d`):
  - `UnknownComponentsComponent` (Kern, `include/ecs/Components.hpp`): Komponenten ohne Handler
    werden beim Laden als JSON aufbewahrt und beim Speichern unverändert zurückgeschrieben
    (`SceneSerializer.cpp`). Auch Einzelsicherung fürs Undo. Bringt ein Build später den
    Handler mit, schreibt er nur seine eigene Fassung. `SceneDeserializer::SetKeepUnknownComponents`
    (aus in der Runtime `KromSceneManager.cpp` und beim Export-Build in `KromEditorApp.cpp`,
    damit Editor-Komponenten nicht in die `.kscene` geraten).
  - `addons/editor/EditorExtension.hpp/.cpp`: `IEditorExtension` mit Komponenten, Szenen-Handlern,
    Duplizieren, Einträgen für „+ Add Component“, Fenstern im Menü „Ansicht“, Inspector-Abschnitten
    und Zeichnen im Viewport. Angeschlossen in `EditorUI.cpp`, `EditorUIProject.cpp`,
    `EditorUIInspector.cpp`, `EditorCommands.cpp` (Speichern, Laden, Undo, Duplizieren) und
    `KromEditorApp.cpp` (Registrierung, Szene speichern/laden, Export).
    `EditorComponentHeader`/`BeginEditorComponentMenu` geben Erweiterungen denselben Abschnittskopf.
  - Inspector zeigt aufbewahrte Komponenten als Abschnitt „Nicht geladene Addons“ (Status orange,
    Liste der Typen, Menü „Aufbewahrte Daten entfernen“), Texte DE/EN.
  - Tests: „Unknown addon components kept on load and save“ (Serialisierung),
    „Editor extensions: components take part in duplicate, play and undo“ (Editor).
  - Noch nicht an der Schnittstelle (kommt mit Schritt 3): Menü „Erstellen“ der Hierarchie,
    Asset-Typen im Asset-Browser, Viewport-Werkzeuge/2D-Umschalter, MCP `AddEditorComponent`.
  - Einschränkung: Entity-IDs in aufbewahrten Komponenten werden beim Laden nicht umgerechnet.
- 2026-12-25, **Schritt 2 erledigt** (Branch `feat/2d`, Option `KROM_WITH_2D`, Standard ON):
  - `addons/sprite2d/`: `engine_sprite2d_data` (Komponenten `SpriteComponent`, `Camera2DComponent`,
    `.sprite`-Sheets, Serialisierung, Sortierung/Batches, 2D-Kamera-Mathe, ohne GPU) und
    `engine_sprite2d` (`SpriteRenderer`, `SpriteView`). Sprites zeichnen im späten Szenen-Pass
    „frame.particles“ vor den Partikeln, mit Tiefentest gegen die 3D-Szene, ohne Tiefe zu schreiben.
    Shader und Pipelines für DX11 und Vulkan; **DX11 hier nicht getestet** (nur Linux/Vulkan).
  - Wrapper: `include/krom2d.h`, `src/app/Krom2DSetup.*` (einziger Haken, Aufrufe in `KromWrapper.cpp`,
    `KromEngineSetup.cpp`, `KromSceneManager.cpp` unter `#ifdef KROM_WITH_2D`),
    `Krom2DSprites.cpp` (Bilder, Sprite-Entities, Sortier-Ebenen), `Krom2DCamera.cpp`
    (`Create2DCamera`, `Set2DMode`/`Set3DMode`/`Is2DMode`, `Camera2DPosition`, `ScreenToVirtual`).
    Bilder bekommen die Pixel pro Einheit der Kamera, damit ein Bildpixel ein virtueller Pixel ist.
  - Beispiel `examples/sprite_2d.cpp` (`sprite_2d_vulkan`, `sprite_2d_dx11`) mit `assets/sprite2d/balls.*`:
    Leertaste 2D/3D, 1/2/3 Stretch-Modus. Läuft unter Vulkan.
  - Tests: Suite „Sprite2D“ (9 Tests: Sheets, JSON, Quad/Pivot/Snap/Flip, Sortierung und Batches,
    Kamera, Serialisierung, SpriteView, Farbschlüssel, Shader).
  - Offen: Script-Funktionen für 2D/3D (mit Schritt 3), `Krom2DImmediate.cpp` (DrawImage),
    Editor fehlt noch ganz (Schritt 3). Bildfolgen-Prüfung (Flimmern beim Scrollen, Pixel-Snap)
    und DX11 stehen aus.
- 2026-12-25, **Schritt 3 gebaut** (Editor; Bildprüfung im Editor steht noch aus):
  - Editor-Schnittstelle erweitert (`EditorExtension.hpp`): Einträge im Menü „Erstellen“,
    eigene Asset-Typen (Kachel, Vorschaubild, Doppelklick, Ziehen), Einträge in den Menüs
    „Erstellen“/Rechtsklick des Asset-Browsers, Ablegen im Viewport, Picking per Strahl,
    Zeichnen in Szenen- und Game-Ansicht, 2D-Dienst für Scripts im Play.
    `EditorAssetField`, `RevealEditorAsset` und `CreateEditorEntity` stehen Erweiterungen offen.
  - 2D-Ansicht im Editor (Toolbar „2D“): schaut gerade auf die XY-Ebene (sehr lange Linse, 1°),
    Verschieben mit rechter/mittlerer Maustaste oder WASD, Zoom zur Maus, XY-Raster, kein
    Achsen-Gizmo. Die 3D-Kamera wird gemerkt und beim Verlassen zurückgesetzt; die Szene speichert
    `editorView2D`.
  - `addons/editor2d/` (`engine_editor2d`, nur mit `KROM_WITH_2D`, `KROM_EDITOR_HAS_2D`):
    Inspector-Karten „Sprite“ (Bild/Sheet-Feld, Frame mit Vorschau, Farbe, Spiegeln,
    Mischmodus, Sortierebene, Reihenfolge) und „Kamera 2D“ (Status Hauptkamera, Startansicht,
    Auflösungen, Skalierung Pixel/Einpassen/Erweitern, Pixel pro Einheit, Pixel einrasten);
    Sprite-Editor für `.sprite` (Bild, Frame-Raster, Anzahl, Spalten, Drehpunkt, Filter,
    Farbschlüssel, Normal-Map vorgesehen; Bildvorschau mit Raster, Frame-Nummern, Klick wählt,
    Animation mit fps, Speichern); Fenster „2D-Einstellungen“ mit Sortierebenen (Name, Y-Sortierung,
    Licht vorgesehen, Reihenfolge, Umbenennen ändert die Sprites der Szene mit, ein Undo-Schritt),
    gespeichert in `sorting_layers.json`. Hierarchie: „2D-Sprite“, „2D-Kamera“. Asset-Browser:
    `.sprite`-Kachel mit erstem Frame, „Sprite-Sheet“ anlegen, Bild → „Sprite-Sheet anlegen“ /
    „Als Sprite in Szene“; Bilder und Sheets in den Viewport ziehen legt Sprites an.
  - Script-ABI 16 (`IScriptContext::GetSprites2D`, `ISprite2DService`): Projekt-Scripts müssen neu
    gebaut werden (macht der Editor vor Play selbst).
  - Gebaut: `krom_editor_vulkan`, `krom_tests`, Wrapper, `sprite_2d_vulkan`; alle Tests grün.
  - **Offen**: Sichtprüfung der neuen Editor-Teile mit einer 2D-Testszene, Bildfolgen nach
    AGENTS.md (ruhend, Kamerafahrt, bewegte Sprites) unter Vulkan **und DX11** (DX11 hier nicht
    testbar), Tests für den 2D-Script-Dienst und die Sortierebenen-Datei.
- 2026-12-26, Schritt 3 nach erster Sichtprüfung (Rückmeldung) überarbeitet:
  - „Erstellen“: Kamera ist ein Untermenü (3D-Kamera, 2D-Kamera), Sprites unter „2D-Objekte“
    (`EditorCreateEntry::group`).
  - Eine Kamera-Karte: mit „Kamera 2D“ entfällt die Karte „Kamera“
    (`IEditorExtension::HidesCameraSection`); „Aktive Kamera“ und Hintergrund stehen in „Kamera 2D“.
  - Schwarzes Bild im Play: die 2D-Kamera stand auf z = 0 in der Sprite-Ebene. `UpdateCameras2D`
    setzt 2D-Kameras jetzt vor die Sprites (z = 10, x/y bleiben); die Game-Ansicht zeigt die
    2D-Kamera auch außerhalb von Play in Panelgröße.
  - Sprite-Editor kommt beim Öffnen nach vorne; „Sprite-Sheet anlegen“ auf einem Bild übernimmt
    das Bild und erkennt Streifen aus quadratischen Frames; Erklärtext, solange kein Bild gesetzt
    ist; Bild-Menü im Asset-Browser zeigt die Bild-Aktionen vor „Erstellen“.
  - Fehler behoben: `SetCamera2D` las nach `Add` über einen ungültigen Zeiger; `RegisterEditor2D`
    registrierte nach `ClearEditorExtensions` nichts mehr.
  - Tests: Suite „Editor2D“ (6 Tests: 2D-Kamera anlegen, Kamera 2D an Kamera, Kamera vor die
    Sprites, Play/Undo/Duplizieren, Sortierebenen-Datei, Script-Dienst); `krom_tests --2d`.
- 2026-12-26, **Schritt 3 abgeschlossen**: 2D-Gizmos (Verschieben/Skalieren nur X/Y, Drehen nur
  um Z, auch über die Mitte), Verschieben rastet in der 2D-Ansicht auf ganze virtuelle Pixel der
  2D-Hauptkamera ein (Raster-Einrasten hat Vorrang, Strg kehrt um), Pixel-Raster beim
  Hineinzoomen. Offen: Bildfolgen nach AGENTS.md, DX11, Ziehen mit der Maus von Hand prüfen.
- 2026-12-26: 2D-Objekte bleiben in der Ebene. Sprites werden immer flach auf z = 0 gezeichnet
  (`BuildSpriteQuad`: nur x/y, Drehung um z als Twist, Skalierung x/y; z und Kippungen aus Editor,
  Script oder Wrapper zählen nicht). 2D-Kameras werden in `UpdateCameras2D` gerade gestellt.
  Transform-Karte und Gizmos zeigen für Sprites/2D-Kameras nur Position X/Y, Drehung Z,
  Skalierung X/Y (`IEditorExtension::IsPlanar2D`). Tests in „Editor2D“.
- 2026-12-26, **Schritt 4 (Animation) abgeschlossen**:
  - Daten: Clips im `.sprite` (`clips`: Name, Frames – leer = alle –, fps, Schleife, Ereignisse
    je Schritt); `SpriteAnimatorComponent` (Clip, beim Start abspielen, Geschwindigkeit; Laufzeit
    wird nicht gespeichert). `UpdateSpriteAnimators` läuft im Spiel (Wrapper vor dem Tick,
    Editor-Play über `IEditorExtension::UpdatePlay`), nicht in der bearbeiteten Szene. Ohne
    Schleife bleibt der letzte Frame stehen und es kommt das Ereignis „end“.
  - Wrapper (`src/app/Krom2DAnimation.cpp`, Clips in `Krom2DSprites.cpp`): `DefineSpriteClip`,
    `SpriteClipEvent`, `SpritePlay`, `SpriteStop`, `SpritePlaying`, `SpriteAnimSpeed`,
    `SpriteEvent`; das Beispiel `sprite_2d` spielt seine Bälle damit ab.
  - Scripts (ABI 16, noch nicht veröffentlicht): `PlaySpriteAnimation`, `StopSpriteAnimation`,
    `IsSpriteAnimationPlaying`, `SetSpriteAnimationSpeed`, `SpriteAnimationEvent`.
  - Editor: Karte „Sprite-Animator“ (Clip-Auswahl aus dem Sheet, Statuszeile, „Clips bearbeiten“,
    Kopieren/Einfügen/Entfernen), Add Component bringt fehlendes Sprite mit; Sprite-Editor mit
    Clip-Liste (anlegen, umbenennen – Animatoren der Szene folgen –, fps, Schleife, löschen),
    Zeitleiste mit Vorschaubildern (Ziehen ordnet um, Rechtsklick entfernt/dupliziert, +/Doppelklick
    ins Bild fügt an, Ereignis je Schritt) und Vorschau des gewählten Clips.
  - DemoProject: `PartikelPruef/flammen.sprite` (Clip „brennen“, Schleife) und
    `feuerball.sprite` („explosion“, einmalig, Ereignis „knall“) in „Scene 2D“; im Play geprüft.
  - Tests: Sprite2D +3 (Animator, Clip-Schritte, Script-Dienst), JSON- und Serialisierungstest
    erweitert, Editor2D +1 (Animator per Add Component, Undo, Duplizieren).
  - Offen: DX11 nicht getestet; Clip-Zeitleiste mit der Maus von Hand prüfen; MCP `component_add`
    kennt die 2D-Komponenten noch nicht (Szene wurde für die Prüfung in der Datei ergänzt).
- 2026-12-26, **Schritt 5 (2D-Kollision)**:
  - Daten (`addons/sprite2d/Collision2D*.cpp`, ohne Physik-Engine): `Collider2DComponent`
    (Formen Rechteck, Kreis, konvexes Polygon bis 16 Punkte, Pixel; ohne Form das Rechteck des
    Frames; Trigger; Ebene 0..31 und Maske). Formen drehen und skalieren mit dem Sprite
    (`SpritePlacement`, dieselbe Lage wie beim Zeichnen) und spiegeln sich mit seinem Flip um die
    Frame-Mitte. Ein Objekt ohne Eltern zählt sofort mit seiner eigenen Transform (ein Move im
    selben Tick gilt schon).
  - Schmalphase: trennende Achsen (Polygon/Kreis, mit Normale und Tiefe), Pixelmasken Pixel für
    Pixel nur im Überlappungsrechteck (giDX2D), Pixel gegen Formen über die Pixelmitten. Masken
    entstehen beim Laden des Bilds (Alpha ab 128, Colorkey zählt als leer), 1 Bit je Pixel.
  - Abfragen `Overlap2D`, `PixelCollide2D` (ohne Collider), `QueryPoint2D`, `Raycast2D` (auch durch
    Pixelmasken), `FrontMost2D`; `Collision2DWorld`: Sweep über x, Ebene/Maske beider, Enter/Exit
    je Paar, Berührt; läuft im Spiel nach den Animationen vor Tick und Scripts.
  - Wrapper (`src/app/Krom2DCollision.cpp`, Pixel, y nach unten): `SpriteCollider`,
    `SpriteColliderRect/Circle/Polygon/Auto/Pixel`, `RemoveSpriteCollider`, `SpriteCollisionLayer`,
    `SpriteTrigger`, `SpriteOverlap`, `SpriteContact`, `SpriteCollide`, `SpriteHitEnter/Exit`,
    `SpriteTouching`, `SpriteAt`, `SpriteRaycast`. Das Beispiel `sprite_2d` lässt Bälle bei
    Berührung aufleuchten.
  - Scripts (ABI 16, unveröffentlicht): `SpriteOverlaps`, `SpritePixelsTouch`,
    `CollisionEntered2D`, `CollisionExited2D`, `IsTouching2D`, `ColliderAt2D`, `Raycast2D`.
  - Editor: Karte „Collider 2D“ (Status, Trigger, Ebene, „Kollidiert mit“, Formen mit Art,
    Versatz/Größe/Radius/Punkten, „An Sprite anpassen“, „Aus Alpha“), Add Component, Duplizieren,
    Umrisse ausgewählter Collider in den Ansichten (grün, Trigger blau). DemoProject „Scene 2D“:
    Flamme (Frame-Rechteck) und Feuerball (Trigger-Kreis).
  - Tests: Suite „Collision2D“ (8), Editor2D +1; alle 848 Tests grün.
  - Offen: Polygon im Sprite-Editor / in der Ansicht mit der Maus bearbeiten (heute Zahlen im
    Inspector und „Aus Alpha“); Formen je Frame im `.sprite`; Pixel gegen Pixel tastet die
    Pixelmitten ab (Überlappungen unter einem halben Pixel zählen nicht); DX11 nicht getestet.
- 2026-12-26, **Collider-Karte überarbeitet, Punkte in der Ansicht**:
  - Polygonpunkte in der Szenenansicht (wie Godot): „Punkte bearbeiten“ an der Polygon-Form;
    Punkt ziehen verschiebt, Linksklick daneben fügt in die nächste Kante ein, Rechtsklick auf
    einen Punkt löscht (mindestens 3), Esc beendet; im 2D-Modus auf ganze Pixel. Ein Ziehen ist
    ein Undo-Schritt. Kern: `IEditorExtension::UpdateViewportInput` (sperrt Gizmo und Auswahl),
    `EditorWorldToScreen`, `EditorScreenRay`, `EditorMouseInSceneView`;
    `ColliderSpace2D`/`BuildColliderSpace2D` in `Collision2D.hpp`.
  - Add Component legt sofort ein Rechteck um die deckenden Pixel an. Ein breiter Knopf
    „Form hinzufügen“ mit Menü (Rechteck, Kreis, Polygon, Pixel); Aktionen an der Form
    („An Sprite anpassen“ am Rechteck, „Aus Alpha“ am Polygon), Punkte als Zahlen zugeklappt.
  - Kollisionsebenen mit Namen (`collisionLayers` in `sorting_layers.json`, Fenster
    2D-Einstellungen); Ebene und „Kollidiert mit“ zugeklappt unter „Erweitert“, Standard alle
    mit allen. Namen sind nur Editor-Hilfe; Wrapper und Scripts arbeiten mit Nummern.
  - Offen: Maus-Bearbeitung von Hand prüfen; DX11; `BuildBody2D` könnte `ColliderSpace2D` nutzen.
- 2026-12-26, **Schritt 7 (Testspiele)**:
  - `examples/snake_2d.cpp` und `examples/detriz_2d.cpp`: ²Snake und DetriZ aus giDX2D
    (Code und Grafiken des Autors, Grafiken in `assets/games/`), Spiellogik fast wörtlich
    übernommen. Statt `drawimage` pro Bild: Sprite-Entities je Bildschirm und je Feld, die
    gezeigt/versteckt werden; statt blockierender Schleifen ein Zustandsautomat in `Krom::Run`.
    Rekord in `snake_score.dat` / `detriz_score.dat`. `--demo` spielt selbst (KI) und endet nach 12 s.
  - Dafür neu im Wrapper (`src/app/Krom2DScreen.cpp`): `CameraColor` (color/cls), `Text2D` und
    `TextWidth2D` (print, in virtuellen Pixeln, skaliert mit dem Fenster).
  - Neu im Forward-Addon: Tonemap-Operator `None` (Farben unverändert, nur 0..1), auch im
    Projekt-Dialog, MCP und Scripts. Die Spiele schalten ihn ein: die BMPs erscheinen
    pixelgenau in ihren Farben (geprüft: Hintergrund 67,163,116 = Vorgabe). Mit AgX waren die
    Farben vorher verfälscht; Szenen behalten ihren Operator.
  - Geprüft (Vulkan): Menüs, Spielfeld, Farbschlüssel, Text, Demo-Läufe ohne Fehler.
  - Offen: Ton (giDX2D hatte keinen in diesen Beispielen); Schriftarten (Arial/Courier) werden
    durch die Standardschrift ersetzt; DX11 nicht getestet.
- 2026-12-26, **Schritt 6 (Physik über Jolt)**:
  - Physik-Addon: `addons/physics/PhysicsShapeSource.hpp` (Jolt-frei, nur Header): ein anderes
    Addon meldet Körper und Formen an (`PhysicsWorld::SetShapeSource`,
    `GameSimulationHooks::physicsShapes`). Neue Jolt-Formen Zylinder und konvexe Hülle; Körper
    mit `planar` bekommen `EAllowedDOFs::Plane2D`. `PhysicsWorld::SetGravity`/`Gravity`,
    `IPhysicsService::SetGravity`/`GetGravity`, `GameSimulation::PhysicsService()` für Hosts.
    Die Physik kennt kein 2D.
  - 2D-Addon: `Rigidbody2DComponent` (statisch/dynamisch/kinematisch, Masse, Reibung,
    Abprallen, Dämpfung, Schwerkraftfaktor, nicht drehen) mit Speicherung;
    `Physics2DShapes` (`addons/sprite2d/Physics2D.*`) macht feste Collider2D-Formen zu flachen
    Jolt-Formen (Rechteck → Box, Kreis → Zylinder auf Z, Polygon → Prisma-Hülle, Pixel → Hülle
    der deckenden Pixel, leer → Frame-Rechteck; Trigger bleiben 2D-Kollision). Tiefe ±0,5.
  - Wrapper (`src/app/Krom2DPhysics.cpp`, über `IPhysicsService`, linkt ohne Jolt):
    `SpriteBody`, `RemoveSpriteBody`, `SpriteBodyMaterial`, `SpriteBodyDamping`,
    `SpriteGravityScale`, `SpriteFixedRotation`, `SpriteVelocity`, `SpriteGetVelocity`,
    `SpriteImpulse`, `SpriteForce`, `Gravity2D` — alles in virtuellen Pixeln (y nach unten).
  - Scripts: `SetVelocity2D`, `GetVelocity2D`, `AddImpulse2D`, `AddForce2D`, `SetGravity2D`
    (ISprite2DService, ABI 16 unveröffentlicht); Kollisions-Events der Körper wie in 3D.
  - Editor: Karte „Rigidbody 2D“, Add Component (legt eine Box an, wenn kein Collider da ist),
    Duplizieren; Play nutzt die Physik der GameSimulation. Testszene DemoProject „Physik 2D“.
  - Beispiel `examples/physics_2d.cpp` (Kisten und Bälle auf Boden und Schrägen).
  - Tests: Suite „Physics2D“ (5, auch skalierte Kreise), Editor2D +1.
  - Geprüft (Vulkan): Wrapper-Beispiel und Editor-Play; Körper bleiben in der Ebene, Stapel
    stehen, Bälle prallen ab; keine Log-Warnungen.
  - Offen: 2D-Kollisionsebenen/-masken gelten in Jolt noch nicht (alle festen Körper
    stoßen zusammen); Gelenke; Raycast der Physik in Pixeln; DX11 nicht getestet.
- 2026-12-26: Schritt 8 (Ausbau).
  - 9-Slice: Sheet-Ränder `slice` (links, oben, rechts, unten) in `.sprite`; Sprite-Darstellung
    „Normal“/„9-Slice“ mit Größe. Ränder behalten ihre Größe und schrumpfen gemeinsam, wenn
    das Sprite schmaler ist; Spiegeln tauscht die Ränder. Der Standard-Collider ist die Größe.
  - Tilemap: `TilemapComponent` (Kachelsatz = Frames eines Sheets oder Bildes, Spalten, Zeilen,
    Farbe, Sortier-Ebene, Order); gespeichert als ein kurzer Text pro Zeile. Ein Collider2D ohne
    Formen macht gefüllte Zellen fest (Reihen werden zu einem Rechteck), auch für Jolt
    (Rigidbody 2D „Statisch“). Eine Verschiebung für die ganze Karte beim Pixel-Snap.
  - 2D-Licht: `Light2DComponent` (Punkt mit Radius, Abfall, Höhe; Global = Umgebungslicht).
    Gerechnet im Sprite-Shader: Umgebung plus bis zu 16 Punktlichter (die stärksten, feste
    Reihenfolge), nur für beleuchtete Batches. Ohne Licht in der Szene bleibt alles wie vorher;
    Ebenen mit `lit = false` und additive Sprites bleiben unbeleuchtet. Normal-Maps der Sheets
    werden mit Drehung und Spiegeln des Sprites gedreht. Abweichung vom Plan: keine Lichttextur
    und kein eigenes Addon, weil der Shader-Weg ohne zusätzlichen Pass auskommt.
  - Nähte: der Shader klemmt die UV auf das eigene Frame (einen halben Texel nach innen), damit
    Randpixel von Kacheln und 9-Slice-Teilen nie das Nachbar-Frame zeigen (vorher sichtbar als
    helle Spalte an jeder Kachelgrenze).
  - Wrapper: `CreateTilemap`, `SetTile`, `GetTile`, `FillTiles`, `ResizeTilemap`, `TileAt`,
    `TilemapCollision`, `TilemapOrder`, `TilemapColor` (`Krom2DTiles.cpp`); `CreateLight2D`,
    `Light2DColor`, `Light2DRadius`, `Light2DHeight`, `Light2DEnable`, `SpriteNormalMap`
    (`Krom2DLight.cpp`); `SpriteSlice`, `SpriteSize`, `SortingLayerLit`.
  - Scripts: `SetTile2D`, `GetTile2D`, `TileAt2D`, `SetSpriteSize2D`, `SetLight2D`,
    `SetLight2DEnabled`.
  - Editor: Karten „Tilemap“ (Kachelsatz, Größe, Palette, Malen: links malt, rechts löscht,
    Esc beendet, ein Strich = ein Undo-Schritt; Kollision an/aus) und „Licht 2D“; Sprite-Karte
    mit Darstellung und Größe; Sprite-Editor mit 9-Slice-Rändern (im Bild grün) und Normal-Map;
    Gizmos (Kachelraster beim Malen, Licht-Symbol, Radius); Erstellen-Menü Tilemap, Licht 2D,
    Globales Licht 2D. Testszene DemoProject „Welt 2D“.
  - Beispiel `examples/world_2d.cpp` (Höhle aus Kacheln, Fackeln, Lampe, 9-Slice-Panel, Bälle
    auf den Kacheln); `--demo` prüft die Befehle und endet mit Code 2 bei einem Fehler.
  - Tests: Sprite2D +5, Physics2D +1 (Tilemap als Boden), Editor2D +1.
  - Geprüft (Vulkan): Beispiel als Bildfolge (Nähte gemessen und behoben, Fackeln flackern
    gleichmäßig), Editor-Szene, Play (Kisten liegen auf den Kacheln), Kamerafahrt im Editor.
  - Offen: Schatten (Occluder aus den Collider-Polygonen); Kollision pro Kachel (jetzt ist
    jede gefüllte Zelle fest, auch Wasser); Kachel-Animation und Auto-Tiles; Rechteck-/Füll-
    Werkzeug beim Malen; Bedienung mit der Maus im Editor nicht von mir geprüft; DX11 nicht
    getestet; der Wrapper kennt keine absolute Mausposition.
- **Schritt 9 (2026-12-26): offene Punkte aus Schritt 8, DetriZ im Editor**
  - Kollision pro Kachel: im `.sprite` stehen Kachel-Angaben (`tiles`: `solid`, `animation`,
    `fps`). Kacheln mit `solid = false` (Wasser) sind in der eigenen Kollision und in Jolt nicht fest.
  - Kachel-Animation: eine Kachel zeigt der Reihe nach ihre Frames (`AnimatedTile`); die Zeit kommt
    aus `SpriteView` (eigene Uhr), also läuft sie auch in der Editor-Ansicht.
  - Auto-Tiles: Terrains im `.sprite` (`terrains`: Name und 16 Frames, Bitmaske N=1, O=2, S=4,
    W=8). `PaintTerrain2D` setzt die Zellen und passt sie und ihre Nachbarn an; fehlt eine
    Kombination, wird die ähnlichste genommen. Rechteck (`TileRectCells`) und Füllen
    (`TileFloodCells`) in `Tilemap2D.cpp`.
  - 2D-Schatten: `ShadowCaster2DComponent` (Form = Collider-Formen, ohne Collider die Standardform),
    `Light2DComponent.shadows` und `shadowStrength`. Der Shader prüft für jedes Pixel die Strecke
    zum Licht gegen die zum Licht zeigenden Kanten (höchstens 256 für alle Lichter, die nächsten
    zuerst); ein Sprite wirft keinen Schatten auf sich selbst, außer mit `selfShadow`.
  - Wrapper: `MouseX`, `MouseY`, `MouseButtonHit`, `MouseButtonReleased` (`krom.h`), `MouseX2D`,
    `MouseY2D`, `FloodFillTiles`, `IsTileSolid`, `TileSolid`, `TileAnimation`, `TileTerrain`,
    `PaintTerrain`, `Light2DShadows`, `ShadowCaster` (`krom2d.h`).
  - Scripts: `FillTiles2D`, `PaintTerrain2D`, `IsTileSolid2D`, `SetLight2DShadows`,
    `SetShadowCaster2D`, `DrawText2D` und `MeasureText2D` (Text in virtuellen Pixeln wie
    `Krom::Text2D`). Der 2D-Dienst der Scripts kennt jetzt in jedem Frame die Größe des Game-Reiters.
  - Editor: Tilemap-Karte mit Terrain-Chips, Werkzeug Pinsel / Rechteck / Füllen, Marken in der
    Palette (blaue Ecke = durchlässig, gelbes Dreieck = animiert); Sprite-Editor mit „Kachel in
    Tilemaps“ (Fest, Animation, Bilder/s) und Terrains (4x4-Raster, 16 Frames ab Frame zuordnen);
    Karte „Shadow Caster 2D“, Licht-Karte mit Schatten und Stärke; Licht-Symbole im Viewport
    (Sonne = global, Glühbirne = Punkt) zum Anklicken.
  - MCP: `component_add` kennt die Komponenten der Erweiterungen (Typname); neues Werkzeug
    `viewport_mouse` (Maus in der Szene oder im Fenster, Tasten, Mausrad; vor einem Klick an
    neuer Stelle ein Frame Hover); `script_create` meldet den richtigen Klassennamen.
  - DetriZ als Editor-Spiel: Szene „DetriZ“ im DemoProject (Camera2D 440 x 480, Bilder in
    `Sprites2D/DetriZ`, Feld, Stein und Vorschau als Tilemaps aus `block.sprite`), Script
    `Scripts/DetriZ/DetriZ` am Objekt „Spiel“; Feld `demo` lässt es selbst spielen.
  - Tests: Sprite2D +5, Editor2D +1; ganze Suite 867 ok.
  - Geprüft (Vulkan): `world_2d --demo` (Exit 0) und Bilder (Schatten, Terrain-Säule); im Editor per
    `viewport_mouse` Rechteck, Füllen und Terrain-Pinsel; Sprite-Editor-Kachelbereich; UI-Layout
    (`hud.kui`) über einer 2D-Szene in Play; DetriZ in Play (Menü, Demo-Spiel mit Reihen löschen).
  - Offen: DX11 nicht getestet; Schatten nach AGENTS.md nur als Standbilder und kurze Folgen
    geprüft, nicht als lange Kamerafahrt mit ausgeschalteten Fackeln; DetriZ mit der Tastatur
    im Game-Reiter nicht von mir gespielt (die Logik ist die des Wrapper-DetriZ); der Wrapper hat
    keinen Befehl, ein `.kui`-Layout direkt zu zeigen (Layouts einer geladenen Szene erscheinen).
