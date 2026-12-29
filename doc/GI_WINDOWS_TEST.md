# Auftrag an die Windows-KI

Teste den Branch `perf/gi-parallel-cascades` unter Windows auf Vulkan und
DirectX 11. Lies zuerst `AGENTS.md` und `doc/GI_PARALLEL.md`. Verwende einen
sauberen Worktree und eine Kopie von `projects/DemoProject`. Bewahre lokale
Änderungen und die Original-Szenen. Keine Screenshots anfertigen.

## Build und Testläufe

Baue `krom_editor_vulkan`, `krom_editor_dx11` und `krom_tests` mit der
Konfiguration x64-Release aus `CMakeSettings.json`. Führe `krom_tests.exe --gi`
aus und nenne übersprungene Tests. Prüfe, dass die aktuellen Shader geladen werden.

Starte jeden Lauf in einem neuen Editorprozess aus derselben PowerShell,
in der du die Variablen setzt. Verwende für beide Backends zunächst die Referenz.

```powershell
$env:KROM_RC_PROBE_THREADS = '8x8'
$env:KROM_RC_TRACE_THREADS = '8x8'
$env:KROM_RC_SELECT_THREADS = '1'
$env:KROM_RC_BIN_THREADS = '64'
$env:KROM_OPT_RC_BATCH = '0'
$env:KROM_OPT_RC_OVERLAP = '0'
$env:KROM_EXPERIMENT_BVH4_REFIT = '0'
```

Ändere für den zweiten Lauf auf beiden Backends diese drei Werte.

```powershell
$env:KROM_RC_SELECT_THREADS = '64'
$env:KROM_RC_BIN_THREADS = '128'
$env:KROM_OPT_RC_BATCH = '1'
```

Teste zusätzlich nur unter Vulkan die Linux-Schlusskonfiguration.

```powershell
$env:KROM_OPT_RC_OVERLAP = '1'
```

Overlap ist nur für Vulkan implementiert. Setze es vor dem nächsten
Referenzlauf wieder auf 0. Die Standardwerte für die Lichtauswahl sind
64 unter Vulkan und 1 unter DX11. Die Testwerte sind keine neuen Defaults.

## Messung und Abnahme

- Öffne „level 3“ mit aktiver GI und Radiance Cascades. Starte Play,
  fokussiere die Spielansicht und drücke einmal **2** für die Rotation.
  Kontrolliere die Bewegung und rund 2.006 Entitäten. Halte Kamera, GI,
  VSync, Auflösung und Last gleich. Die Linux-Spielansicht hatte 1181 × 731 Pixel.
- Miss nach 240 Aufwärmframes 1.000 Frames je Variante. Erfasse GPU-Zeiten
  über gültige GPU-Zeitstempel und FPS über die verstrichene Framezeit.
  Die Linux-Messung nutzte eine lokale Instrumentierung mit festem
  Simulationsschritt von 1/60 s. Der mitgelieferte Standardlauf `--perf`
  drückt die Taste 2 nicht automatisch und hat andere Messintervalle.
  Dokumentiere Abweichungen und fehlende Zeitstempel.
- Prüfe „Room 2“ mit GI auf beiden Backends im laufenden Bild bei Stillstand,
  langsamer Kamerafahrt, nach dem Anhalten und mit bewegten Objekten.
  Achte auf Flecken an Wänden und Böden, Helligkeitssprünge und Reflexionen.
  Vergleiche die bekannten Schwankungen auf dem dunklen Boden und an der
  weichen Schattenkante mit der Referenz. Bei neuen Artefakten die betroffene
  Option einzeln isolieren und deaktiviert lassen.
- Prüfe Vulkan separat mit Synchronisationsvalidierung und aktivierter
  Shader-Zugriffsheuristik. Setze in vk_layer_settings.txt bei aktuellen SDKs
  zusätzlich zu `khronos_validation.validate_sync = true` auch
  `khronos_validation.syncval_shader_accesses_heuristic = true` und
  `khronos_validation.enable_message_limit = false`. Kontrolliere im
  Layer-Protokoll, dass Synchronisationsvalidierung aktiv ist. Prüfe neben
  den drei Zeitvarianten auch Overlap mit ausgeschaltetem Batching.
  Bei `df15a3f` meldete der Layer Konflikte an Bindung 24 und bei Overlap
  zusätzlich an Bindung 49. Prüfe auch die bekannte RGBA/BGRA-Meldung ohne
  Overlap. Keine Freigabe bei ungeklärten Konflikten.
- Berichte pro Backend und Variante GPU-Median, P95, Mittelwert, FPS,
  Bildstabilität und Validierungsmeldungen. Nenne Commit, GPU und Treiber.
  Lass die Standardwerte unverändert.

Linux-Vergleich auf einer GTX 1660 SUPER, je ein Lauf mit gleicher Rotation.

| Vulkan | GPU-Median | GPU-P95 | GPU-Mittel | FPS |
|---|---:|---:|---:|---:|
| Referenz | 12,96 ms | 14,58 ms | 13,28 ms | 74,11 |
| Mit Bins 128, Lichtauswahl 64, Batching und Overlap | 12,52 ms | 14,02 ms | 12,58 ms | 78,40 |
