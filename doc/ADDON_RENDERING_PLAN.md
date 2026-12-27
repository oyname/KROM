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
