# KROM – Rendering als Add-ons

Planungsstand 27.12.2026 · Rendering 85518de · WebGPU 34a6bea mit laufenden lokalen Änderungen · gemeinsame Basis 49df4f0

## Arbeitsaufteilung

Der WebGPU-Branch verantwortet addons/webgpu, addons/web_renderer, KromWebRuntime.cmake, KromWrapper und KromSceneManager. Der Rendering-Branch lässt diese Dateien unangetastet. Beide verwenden den vorhandenen RenderGraph. Native WebGPU-Typen bleiben außerhalb des Kerns. Eine Portierung der Desktop-GI auf WebGPU ist eine eigene Entscheidung.

## Erste Arbeiten parallel durchführen

1. **Shader-Varianten** – Die neun KROM_OPT-Schalter aus ShaderCompilerShared.cpp in die zuständigen Add-ons verlagern. Alle Aufrufer einschließlich Reflexionen erfassen. Vorhandene generische Define-Übergabe nutzen. Vorher und nachher dieselben Varianten für Vulkan und DX11 kompilieren. Cache-Treffer bei identischen Defines und getrennte Einträge bei geänderten Defines prüfen. Ohne Schalter muss dieselbe Variante entstehen.
2. **BVH** – KROM_EXPERIMENT_BVH4_REFIT im Add-on scene_bvh auswerten. SceneBvh erhält die Strategie explizit mit bisherigem Standard. Refit und Neuaufbau bei Bewegung, geänderter Topologie und Strategiewechsel innerhalb derselben Version gegen Referenztreffer prüfen.
3. **Grenztests** – Bestehende CMake-Prüfungen und test_addon_contracts erweitern. Direkte und transitive Abhängigkeiten sowie konkrete Experimentnamen in gemeinsamen Schichten prüfen. Negativtest mit absichtlichem Verstoß. Minimalbau, Runtime ohne Cascades und Runtime ohne beide GI-Add-ons vollständig linken. Editor separat mit seinen Pflichtmodulen bauen.

Jeden Schritt einzeln testen und committen. Schritte 1 und 2 dürfen unabhängig landen. Die zugehörigen Grenztests müssen dabei grün sein.

## GI erweitern

4. Im Add-on surface_cache den einzelnen externalGather durch eine Auswahl über stabile IDs ergänzen. ISurfaceCacheGather beibehalten. Screen Probes bleiben intern verfügbar. Doppelte IDs ablehnen, nur eigene Registrierung entfernen, pro Frame genau einen Anbieter auswählen. Beim Wechsel die GI-Historie invalidieren. Mit zwei Testanbietern Auswahl, Abmeldung, erneute Registrierung und Shutdown prüfen.
5. Alte Projekte mit cascades und screen_probes unverändert laden. Fehlende ID behält den bisherigen Standard. Unbekannte ID beim Speichern erhalten, zur Laufzeit einmal warnen und auf verfügbare Cascades oder Screen Probes zurückfallen. Ohne Surface Cache bleibt GI aus. Serialisierung und Auswahl getrennt testen.
6. Erst nach Abgleich mit aktuellem main die Auswahl in KromRenderSettings und EditorUIProject anbinden. EditorUIProject.cpp hat sich seit der gemeinsamen Basis geändert. Verfügbare Anbieter aus der Registrierung lesen. Bestehende Einstellungen und Projektdateien erhalten. WebGPU-Tests Basic, Quality und Sprites im integrierten Stand wiederholen.

## Messung und Freigabe

Vor dem ersten Codewechsel den unveränderten Stand und die Testeinstellungen sichern. Level 3 als eigenständiges Spiel auf GTX 1660 bei 720p und 1080p mit identischer Kamerafahrt, Aufwärmphase, MSAA, TAA, SSR und GI-Einstellungen messen. Je Konfiguration mindestens drei abwechselnde Referenz- und Kandidatenläufe. FPS, mediane und P95-Framezeit sowie GPU-Zeit je GI-Pass protokollieren. GI aus dient zur Einordnung der Mehrkosten.

Für Vulkan und DX11 getrennt Bildfolgen in Room 2 mit aktiver GI vergleichen. Kamera still, langsame Fahrt, Anhalten und bewegte Objekte prüfen. Weiße Wände, Boden, Reflexionen, Schatten hinter Objekten, Flecken und Helligkeitssprünge gegen wiederholte Referenzläufe prüfen. Die früher behobenen Schatten und das Wandflimmern dürfen nicht zurückkehren. Bekannte Risiken der deaktivierten Versuche sind dunklere rote Wände bei Skip Sky und unruhigere Böden bei Screen Probes.

Kein FPS-Verlust und keine schlechtere Bildstabilität. Bei unklaren Messungen erneut messen. Fehlende DX11- oder Bildprüfung offen ausweisen und betroffene Optimierungen deaktiviert lassen. Erst nach Profiling über einen weiteren GI-Anbieter entscheiden. Ein Prototyp bleibt ein separates, standardmäßig deaktiviertes Add-on.

## Umsetzungsstand am 27.12.2026

Der Desktop-Stand bis `57463af` trennt die BVH-Strategie und die neun Shader-Schalter vom gemeinsamen Code. Standardmäßig bleibt der bisherige Neuaufbau aktiv. Die Opt-ins werden beim Start gelesen. Eine bereits aktuelle BVH bleibt für alle Leser desselben Geometriestands gültig. Der Rotationstest mit 1.000 Objekten und 256 Refits ergab 7.582 Treffer und keine Abweichung zur binären Referenz.

Der Surface Cache verwaltet GI-Anbieter pro Ressourceninstanz. Unbekannte IDs bleiben gespeichert. Bei einem fehlenden Anbieter verwendet KROM den registrierten Standard. Fehlt auch dieser, übernimmt Screen Probes. Ein später registrierter Anbieter übernimmt die angeforderte ID. Abmeldung prüft die Identität des Besitzers. Beim Wechsel werden der Cache und die Bildhistorien der Ansichten zurückgesetzt. Der Editor listet verfügbare Verfahren. Ein neuer Anbieter muss weiterhin als Feature eingebunden werden. Dies ist kein dynamischer Plugin-Loader.

### Tests und Abgrenzung zum Web-Branch

- Minimalprofil mit Debug und Sanitizern 3/3, Release mit DXC 5/5. Die beiden absichtlichen Verstöße in einem isolierten Testprojekt wurden erkannt. Der Test auf indirekte Header verwendet die Abhängigkeiten gültiger Ninja-Objekte.
- Vulkan-Editor und eigenständige Runtime gebaut. Zwei reduzierte Vulkan-Konfigurationen mit deaktiviertem Audio und deaktivierter Physik verlinkt, einmal ohne beide GI-Add-ons und einmal ohne Cascades. Die erste Prüfung erfolgte vor der abschließenden Auswahl im Host.
- Auf einer separaten Quellkopie von `57463af` ließ sich der WebGPU-Diff von der gemeinsamen Basis `49df4f0` bis `324c955` vollständig anwenden. Alle drei Tests aus `test_webgpu_architecture.py` und der Quelltext-Grenztest bestanden. Kein Merge und kein Browser-Build dieser Kombination.
- Der Web-Bericht `doc/WEBGPU_RENDERGRAPH.md` bezieht sich auf den Web-Branch. Dessen Diff gegen `34a6bea` lässt die geprüften Kernverzeichnisse, Desktop-Backends und Shader unverändert. Die Quality-Pipeline nutzt den RenderGraph und behält ihre eigene GI-Historie. Die desktopseitige Auswahl von GI-Anbietern steht damit im Browser noch nicht zur Verfügung.
- Laut Web-Bericht sank die Zahl der Submissions im gemessenen Quality-Frame von zwei auf eine. SwiftShader und synchronisierte Browser-Aufnahmen erlauben keine Aussage über GTX-1660-FPS. Der GI-Browserlauf endete trotz 16 gleicher Bildpaare mit Status 143. Hardware-Chrome verlor das Gerät. Die feine Wand-Boden-Linie im nativen Raum war laut Bericht bereits in der Referenz vorhanden.

### Vulkan-Bildfolgen

Room 2, GI mit Radiance Cascades, SSR und Schatten, 960 × 540, Simulation 60 Hz. Vergleich nur bei Startframe 379 und 360 Aufwärmframes. Für Steinboden und weißen Boden je zwei Referenzläufe und ein neuer Lauf. Je 480 Frames mit je 120 Frames Ruhe, Kamerafahrt, Halt und bewegtem Würfel. Eine siebte Folge mit `absent_provider` protokollierte die Warnung und den erfolgreichen Start der Cascades. Die Aufnahmen mit abweichendem Simulationsstart wurden verworfen.

Helligkeitssprünge während der Objektbewegung, 99. Perzentil der absoluten Änderung des mittleren RGB-Werts je 16 × 16 Pixel, in 8-Bit-Farbstufen.

| Fläche | Referenz A | Referenz B | Neue Auswahl |
| --- | ---: | ---: | ---: |
| Wand bei Steinboden | 0,268 | 0,262 | 0,266 |
| Steinboden | 0,520 | 0,494 | 0,514 |
| Wand bei weißem Boden | 0,212 | 0,225 | 0,220 |
| Weißer Boden | 0,789 | 0,746 | 0,771 |

Alle vier P99-Werte liegen zwischen den Referenzen. Einzelne Spitzen der neuen Aufnahme lagen knapp darüber, etwa 0,618 gegenüber maximal 0,602 an der Wand bei weißem Boden. Auch die mittlere Abweichung des gesamten Bildes bei weißem Boden lag während der Kamerafahrt höher als beim Referenzpaar (0,347 gegenüber 0,283). Das ist kein Nachweis einer Verschlechterung oder einer Gleichheit. Die vollständige visuelle Abnahme einschließlich Reflexionen sowie DirectX 11 stehen aus. Keine experimentelle Optimierung wurde standardmäßig aktiviert.

### Level 3 auf der GTX 1660 SUPER

Linux, Vulkan, Release, eigenständige Runtime, 1.000 bewegte Objekte, GI High mit Cascades und 10 m Strahllänge, 2× MSAA, TAA und raytraced SSR. Das temporäre Messprogramm verwirft nach dem Shader-Aufwärmen 120 Frames und misst anschließend 300 Frames je Start. Die Messung liefert mittlere FPS pro Lauf. Sie erfasst keine Framezeit-Perzentile oder GPU-Zeiten pro Pass. Die Kamera stammt aus dem Level.

Beide Stände verwenden dasselbe bisherige A/B-Buildprofil mit MIRROR_MOTION, POSE_REFIT, RAY_OFFSET, REFLECTION_SHADOW und SSR_BUFFER. Die neun Shader-Schalter und BVH4_REFIT waren zur Laufzeit aus. Die Standardkonfiguration im Repository bleibt unverändert. Der Vergleich gilt für dieses Testprofil.

| Höhe | FPS je Lauf davor | FPS je Lauf danach | Median davor | Median danach | Änderung |
| --- | --- | --- | ---: | ---: | ---: |
| 720p | 75,41 / 76,26 / 74,78 | 77,39 / 76,57 / 74,81 | 75,410 | 76,570 | +1,54 % |
| 1080p | 43,94 / 44,18 / 45,15 / 44,96 / 42,52 / 44,11 | 43,49 / 42,17 / 44,05 / 45,38 / 43,42 / 44,06 | 44,145 | 43,770 | -0,85 % |

Die erste 1080p-Serie wurde nach vier vollständigen Läufen abgebrochen (Status 143). Vier weitere Paare liefen nach Abschluss der Galerie-Erstellung. Alle vollständigen Messungen sind enthalten. Die Messbereiche überlappen sich. Die Stichproben belegen weder eine Beschleunigung noch eine Garantie für gleichbleibende FPS.
