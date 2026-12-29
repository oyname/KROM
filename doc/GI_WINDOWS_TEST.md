# GI unter Windows prüfen

Teste den aktuellen Commit unter Vulkan und DirectX 11. Lies zuerst
`AGENTS.md` und [GI_PARALLEL.md](GI_PARALLEL.md). Verwende einen sauberen
Worktree und eine Kopie von `projects/DemoProject`. Bewahre lokale
Änderungen und die Original-Szenen. Keine Screenshots anfertigen.

## Build und Testläufe

Baue `krom_editor_vulkan`, `krom_editor_dx11` und `krom_tests` mit der
Konfiguration x64-Release aus `CMakeSettings.json`. Führe `krom_tests.exe --gi`
aus und nenne übersprungene Tests. Prüfe, dass die aktuellen Shader geladen werden.

Starte jeden Lauf in einem neuen Editorprozess aus derselben PowerShell,
in der du die Variablen setzt. Prüfe zuerst die
[Standardwerte](GI_PARALLEL.md#einstellungen) beider Backends ohne
gesetzte RC-Schalter. Die Auswahl der Emitterklassen verwendet unter
Vulkan 64 Threads und unter DX11 einen Thread.

## Batching isoliert vergleichen

Für den Vergleich bleiben die Threadgrößen in beiden Läufen gleich.
Die folgenden Werte sind Testparameter. Starte die Referenz mit
getrennten Dispatches.

```powershell
$env:KROM_RC_PROBE_THREADS = '8x8'
$env:KROM_RC_TRACE_THREADS = '8x8'
$env:KROM_RC_SELECT_THREADS = '64'
$env:KROM_RC_BIN_THREADS = '128'
$env:KROM_OPT_RC_BATCH = '0'
$env:KROM_EXPERIMENT_BVH4_REFIT = '0'
```

Ändere für den zweiten Lauf ausschließlich `KROM_OPT_RC_BATCH` auf
`1`. Für Detailmessungen in beiden Läufen `KROM_RC_PROFILE=1` setzen.
Addiere je Frame die Zeiten aller ClearBins- und Accumulate-Dispatches
vor der Berechnung von Median und P95. Getrennte Dispatches erzeugen
zusätzliche Profiling-Abfragen. Wiederhole die Messung mit umgekehrter
Reihenfolge und berichte die Streuung. Vergleiche mit der früheren
Konfiguration aus 1 Auswahl- und 64 Bin-Threads gesondert ausweisen.

## Messung und Abnahme

- Öffne „level 3“ mit aktiver GI und Radiance Cascades. Starte Play,
  fokussiere die Spielansicht und drücke einmal **2** für die Rotation.
  Kontrolliere die Bewegung und rund 2.006 Entitäten. Halte Kamera, GI,
  VSync, Auflösung und Last gleich. Verwende eine Spielansicht mit 1181 × 731 Pixeln.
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
  Layer-Protokoll, dass die Synchronisationsvalidierung aktiv ist.
  Prüfe beide Varianten insbesondere auf Konflikte beim Lesen der Tiefe
  (Bindung 24) und an gWork (Bindung 49) sowie auf die bekannte
  RGBA/BGRA-Meldung. Keine Freigabe bei ungeklärten Konflikten.
- Berichte pro Backend und Variante GPU-Median, P95, Mittelwert, FPS,
  Bildstabilität und Validierungsmeldungen. Nenne Commit, GPU und Treiber.
  Lass die Standardwerte unverändert.
