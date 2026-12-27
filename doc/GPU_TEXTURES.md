# GPU-Texturen im Export

## Aktivierung und Rückkehr zum Original

Der Editor bietet unter Build zwei unabhängige Optionen. `settings.gpuTextures` und `settings.assetPacks` sind bei alten und neuen Projekten zunächst aus. Die GPU-Option betrifft Desktop und den WebGPU-Qualitätsmodus. Für den Rückweg die GPU-Option ausschalten und erneut exportieren. Zum Vergleich jeweils ein eigenes leeres Staging-Verzeichnis benutzen. Die CLI erstellt die Inhaltsbäume, der Editor ergänzt Runtime, Shader und Lizenzen.

    cmake --build out/desktop --target krom_texture_encoder -j2
    python -B tools/asset_pack.py <Testkopie> --stage out/reference --loose --no-gpu-textures
    python -B tools/asset_pack.py <Testkopie> --stage out/packed --no-gpu-textures
    python -B tools/asset_pack.py <Testkopie> --stage out/gpu --loose --gpu-textures
    python -B tools/asset_pack.py <Testkopie> --stage out/both --gpu-textures
    python -B tools/web_export.py <Testkopie> --bindings-refreshed --quality --gpu-textures --asset-packs

Unter Windows `_CL_=/MP1` setzen. Builds seriell mit `-j2` ausführen. Für Emscripten und Binaryen jeweils zwei Worker verwenden. Der Encoder wird mit dem Windows-Editor gebaut. Für einen abweichenden Buildpfad `--texture-encoder <EXE>` oder `KROM_TEXTURE_ENCODER` setzen. Der wiederverwendbare Exportcache liegt unter `%LOCALAPPDATA%/KROM/texture-cache` oder `KROM_TEXTURE_CACHE`. Der Schlüssel enthält Quellhash, Rolle, Werkzeughashes, Profil, Mip-Regel und Qualität. Cachetreffer werden auf Header, Länge und CRC geprüft.

## Auswahl

Die Rollen stammen aus Materialslots, Materialgraphen und externen glTF-Bildern. Die optionale Projektdatei `texture-import.json` ordnet relativen Assetpfaden die Werte `original`, `color`, `linear` oder `normal` zu. Für eine verlustfreie Ausnahme genügt beispielsweise

    {"Textures/logo.png":"original"}

| Rolle | GPU-Format | Behandlung |
|---|---|---|
| Farbe, Emission | BC7 sRGB | Farbmips im linearen Raum |
| Lineare Materialdaten | BC7 UNORM | Kanäle bleiben an ihrer Position |
| Tangentennormalen | BC5 UNORM | XY linear, Z aus XY rekonstruiert, Mips renormalisiert, vorhandenes Vorzeichen der Normalenstärke bleibt erhalten |
| Transparenz, UI, Schrift, Sprites, HDR/IBL, unbekannte Rollen | Original | Kein verlustbehafteter Export |

Schon ein nicht vollständig deckender Alphawert überspringt die Kompression. Bei Masken und Transparenz bleiben Farbtexturen auch bei deckender Quelle im Original. BC7 kann selbst den Alphawert 255 auf 254 runden und damit einen Alpha-Test bei Grenzwert 1 verändern. Bei Normalen muss jedes Texel positives oder neutrales Z und eine quadrierte Länge zwischen 0,94 und 1,06 aufweisen. Zusammengesetzte Normalgraphen, eingebettete Bilder und nicht unterstützte Quellformate bleiben im Original. Ein einzelner Dateipfad kann auf dem Desktop mehrere Varianten erhalten. Im Web bleiben mehrdeutige Pfade im Original. Präzisionsdaten und gemeinsam mit UI verwendete, dynamisch adressierte Bilder im Zweifel explizit auf `original` setzen.

`asset-report.json` enthält die Auswahl pro Bild, Ausnahmen, Quelldatei, Format, Mip-Zahl sowie `sourceGpuBytes` und `gpuBytes`. Die GPU-Werte geben die Größe der einzelnen Mip-Ketten an. Mehrfachverwendung, tatsächliche Residency, CPU-Daten, HTTP-Bytes und PAK-Größen sind getrennte Größen.

## Technik

Der Offline-Encoder nutzt [bc7enc und rgbcx](../third_party/bc/README.md) mit der [MIT-Lizenz](../licenses/BC7Enc.txt). Die C++-Implementierung benötigt keinen zusätzlichen Compiler für ISPC. BC7 verwendet bis zu 32 Partitionen mit Farb- bzw. linearen Gewichten, BC5 die HQ-Variante. Vor dem Encodieren verarbeitet der KROM-Importer das Bild. An Blockrändern wiederholt der Encoder den letzten gültigen Texel. Die Reihenfolge ist Mip 0 bis 1 × 1. Pro Mip gelten `ceil(Breite/4) × ceil(Höhe/4) × 16` Byte.

`.kbc` v1 beginnt mit einem 48-Byte-Header in Little Endian. Auf `KROMBC` und die Bytes 1 und 0 folgen sechs 32-Bit-Werte für Rolle (1 Farbe, 2 linear, 3 Normale), Breite, Höhe, Mip-Anzahl, CRC32 des RGBA-Basisbilds und CRC32 der Nutzdaten. Vier Float-Werte enthalten den vor der Kompression berechneten linearen Mittelwert für die Web-GI.

Windows behält die Originale für CPU-Abfragen, GI und Fallback im Export. Die AssetPipeline prüft vor der Erzeugung der GPU-Textur Rolle, Abmessungen, Mips, Quelldaten, Nutzdaten und Geräteunterstützung. Bei einem Fehler bleibt die RGBA-Kette verfügbar. Die BC5-Shaderwahl orientiert sich am tatsächlich erzeugten GPU-Handle. DX11 nutzt bei nicht durch vier teilbaren Basisabmessungen das Original. Vulkan aktiviert die verfügbare BC-Funktion und prüft Sampling, Filterung und Transfer. Die Desktop-Variante spart GPU-Nutzdaten, erhöht aber die ausgelieferte Dateimenge und behält die CPU-Kopie.

Im Web stellt der Export getrennte Pakete für BC und die zugehörigen Originale bereit. Der Loader wählt vor dem Start per Adapterabfrage genau eine Alternative. Ohne Asset-Pakete wird die gewählte Variante für alle Szenen vorab geladen. Im Qualitätsmodus fordert das Gerät BC nur bei Verfügbarkeit an. Vorbereitete Mips gehen direkt an die Queue. Ein Softwaredecoder liefert die Basisstufe für CPU-Abfragen. Bei einem Fehler der zweiten Adapter- oder Geräteanfrage, fehlender BC-Funktion oder fehlerhaften BC-Daten lädt die Seite einmal mit den Originalen neu. Die URL behält andere Optionen. Das Spiel startet dabei von vorn. Im Originalmodus wird ein weiterer Fehler direkt angezeigt. `?originalTextures=1` erzwingt die Originalvariante vor dem Start. WebGPU Basic behält die Bildquellen. Die Messsoftware erfasst Erzeugungs- und Upload-Bytes nach Format. Freigaben per Garbage Collection ohne explizites `destroy()` kann sie bei der Schätzung der Spitze nicht beobachten.

ASTC und ETC2 wären eigene Zielprofile mit zusätzlichen Encodern und Gerätetests. KTX2/Basis als gemeinsame Transportvariante würde einen Transcoder, Zeit und temporären Speicher im Browser benötigen. Solange diese Aufwände nicht gemessen sind, verwenden Geräte ohne BC das Original. Android und iOS haben keine Freigabe.

## Prüfung

    python -B tests/test_asset_gpu.py
    python -B tests/asset_texture_quality.py <Testkopie> out/gpu
    python -B tests/test_web_delivery.py
    node tests/asset_web_variants.cjs <URL>
    python -B tests/capture_gallery.py out/gallery-both --masks 7 --ibl --fixed-60hz --asset-export out/both
    python -B tests/capture_gallery.py out/room-both --room <Raum-Testkopie> --fixed-60hz --asset-export out/room-export

Der optionale Texturvergleich benötigt Pillow und NumPy. Er prüft die Quell- und Produkthashes und decodiert die Basisstufe unabhängig vom Encoder. Für PAK-Ausgaben `--cache <KROM_TEXTURE_CACHE>` ergänzen. Pro Bild vergleicht er maximal 65.536 reproduzierbar ausgewählte Texel. Die Ausgabe enthält Farbfehler in 8-Bit-Kanalwerten und Winkelabweichungen der Normalen in Grad.

Der Browser-Test benötigt Playwright, Chrome mit BC-Unterstützung und einen Qualitäts-Export mit mindestens einer tatsächlich verwendeten BC-Textur. Er prüft die Szenenfolge, GPU-Uploads, Originalmodus sowie je einen simulierten Adapterfehler, Gerätefehler und defekten Download.

Für jede Aufnahme eine inhaltlich passende Testkopie und den zugehörigen Export verwenden. Direktaufruf pro Backend

    krom_editor_loading_tests.exe --gallery <Testkopie>/krom-project.json <Bilderordner> --fixed-60hz --asset-export <Stagingordner>
    krom_editor_loading_tests_dx11.exe --gallery <Testkopie>/krom-project.json <Bilderordner> --fixed-60hz --asset-export <Stagingordner>

Für reproduzierbare Bildvergleiche `--fixed-60hz` in allen Varianten einschließlich der Referenz setzen. Damit bekommt jeder Frame 1/60 s für Shader, Simulation, GI, Belichtung, Sprites und UI. Der Schalter begrenzt die tatsächliche Bildrate nicht. `time_ms` misst weiter die verstrichene Echtzeit. Ohne Schalter bleiben die bisherigen 30 Aufwärmbilder und die Echtzeitsteuerung erhalten.

Nach Shaderbereitschaft setzt der feste Modus die aktive GI zurück. Ab Aufwärmbild 300 prüft er alle 30 Bilder die mittlere Helligkeit jeder 60 × 60 Pixel großen Kachel im fertigen Bild. In zwei aufeinanderfolgenden Intervallen darf die absolute Änderung im Mittel höchstens 0,35 und in jeder Kachel höchstens 2,0 Stufen betragen (8-Bit-RGB gewichtet mit 0,2126 / 0,7152 / 0,0722). Die Aufnahme startet frühestens nach 360 Bildern. Bei Bedarf folgen Blöcke von 60 Bildern, nach 900 ohne Konvergenz bricht der Test ab. Die Prüfung ist für eine ruhende Szene gedacht. Vor dem Vergleich `sim_frame`, `render_frame` und `warmup_frames` in `frames.csv` abgleichen und zuerst die Streuung zweier identischer Referenzläufe bestimmen. Zusätzlich die Echtzeitläufe auf Sprünge bei langen Frameabständen prüfen.

Der Editor behält die Testszene, Skripte und Kameraführung aus der Kopie. Die AssetPipeline löst verfügbare Dateien im Export auf, einschließlich PAK-Mount. Die GPU-Logzeilen `KROM GPU:` auf erfolgreiche Uploads prüfen. Das vollständige Spiel zusätzlich ohne Quellprojekt starten. Für den visuellen Vergleich je 120 Frames bei Ruhe, Fahrt, nach dem Stopp und bei Objektbewegung prüfen. Messablauf und Grenzen stehen in [ASSET_PACKS.md](ASSET_PACKS.md).

Erster Offline-Test mit DemoProject aus dem isolierten Zweig und vollständiger Szenenliste. 17 Varianten mit 520.084.604 Byte RGBA-Mips benötigten 130.038.928 Byte BC-Mips. Der Export mit Zstd samt Prüfung dauerte bei gleichzeitiger Buildlast rund 177 Sekunden. Für WebGallery sank die einzelne Grid-Textur mit sieben Mips von 21.844 auf 5.488 Byte. Die zugehörigen unkodierten Emscripten-Antwortkörper wuchsen von 209 Byte für das PNG auf 5.536 Byte für die BC7-Kette einschließlich Header. Diese Zahlen sind keine Aussage zur gesamten GPU-Belegung oder zur Bildstabilität. Die unabhängigen Vergleiche und die Freigabe pro Profil stehen aus.

### Unabhängiger Dekodiervergleich

Pillow 11.3.0, Basisstufe, fester Zufallsstartwert 42. Für WebGallery Grid waren alle 4.096 RGBA-Texel nach BC7 exakt. Im ersten DemoProject-Export wurden je 65.536 Texel aus 16 BC7-Varianten und einer BC5-Variante ausgewertet. Das größte p95 der absoluten RGB-Kanalfehler betrug 4 von 255. Der größte Einzelwert lag bei 49 von 255 in `Textures/color2.png`. Diese Kanten bei der Bildprüfung besonders beachten. Die Alphaabweichung betrug bis zu 1. Bei der BC5-Variante `apache15_3.png` betrug der mittlere Winkelfehler rund 0,003 Grad, das Maximum 0,65 Grad. Für Mip-Übergänge, Glanzkanten und zeitliche Stabilität bleiben die gerenderten Bildfolgen maßgeblich.
