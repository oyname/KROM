# Partikel: Aussehen, Blend-Modes und Materialien

Gilt für den Emitter (`ParticleEmitterComponent`), im Partikel-Editor wie im
Inspector. Neue Felder stehen neutral: Effekte aus älteren Dateien sehen aus wie
vorher.

## Felder

| Feld in der Datei | Im Editor | Wirkung |
|---|---|---|
| `blendMode` | Mischmodus | `alpha`, `additive`, `premultiplied`, `multiply` |
| `startSize`, `sizeRandom` | Startgröße | Meter; `sizeRandom` = ± Anteil davon (0..1) |
| `sizeOverLifetime` | Größe über Lebensdauer | Faktor auf die Startgröße, 1 = unverändert. Ältere Dateien ohne `startSize` haben hier Meter und werden beim Laden umgerechnet, das Bild bleibt gleich |
| `burstCount`, `burstCountMax` | Burst beim Start | Anzahl; ist `burstCountMax` größer, zufällig zwischen beiden |
| `tint`, `colorVariation` | Tönung | feste Tönung je Partikel, zufällig zwischen den beiden Farben (sRGB) |
| `startRotation`, `rotationRandom` | Startwinkel | Grad, gegen den Uhrzeigersinn |
| `rotationSpeed`, `rotationSpeedRandom` | Drehtempo | Grad pro Sekunde |
| `alignment` | Ausrichten | `camera` zur Kamera, `flight` entlang der Flugrichtung, `upright` steht und dreht sich nur um die Hochachse, `flat` liegt am Boden |
| `noiseStrength` | Noise: Stärke | Meter pro Sekunde, um die Partikel weich zur Seite schlenkern; 0 = aus |
| `noiseFrequency` | Noise: Frequenz | klein = weite Bögen, groß = Zittern |
| `noiseScroll` | Noise: Scroll-Tempo | wie schnell sich die Schlenker mit der Zeit ändern |
| `velocityStretch` | Strecken | Sekunden Flug, um die das Bild länger wird; 0 = aus. Gestreckte Partikel drehen sich nicht. |
| `spawnOffset` | Startpunkt (Hauptobjekt: Position) | Mitte der Spawn-Form in Metern, in den Achsen des Emitters; bleibt beim Platzieren in der Szene erhalten |
| `localSpace` | Mitbewegen | vorhandene Partikel folgen Position und Drehung des Emitters |
| `softDistance` | Weiche Kante | Meter, auf denen das Partikel vor Boden und Wänden ausblendet |
| `startDelay` | Startverzögerung | Sekunden bis zum ersten Partikel, einmal nach dem Start; mit Vorwärmen ohne Wirkung |
| `frameBlend` | Überblenden | blendet jedes Einzelbild in das nächste über |
| `lit` | Beleuchtet | Sonne, Lampen, Schatten und Umgebungslicht färben das Partikel; nur ohne Material, sonst entscheidet das Material |
| `renderMode` | Zeigt | `image` flaches Bild, `model` 3D-Modell. Ältere Dateien mit `sphere` werden als Modell `sphere` gelesen und sehen gleich aus |
| `models` | Modell, Häufigkeit | Liste aus `path` und `weight`. `path`: `.glb`, `.gltf` oder `.kmesh` relativ zu `Assets`, oder eine eingebaute Form (`@builtin/cube`, `sphere`, `cylinder`, `capsule`, `cone`, `plane`, `quad`); `#mesh/2` am Ende wählt ein Mesh der Datei. Jedes Partikel zeigt zufällig eines davon, `weight` sagt im Verhältnis zu den anderen, wie oft (0 = nie). Ältere Dateien mit `modelPath` werden als Liste mit einem Modell gelesen. Füllen im Editor: „+ Modell hinzufügen“ für die eingebauten Formen; Modelle des Projekts als Dateien oder ganze Ordner aus dem Asset-Browser auf die Liste ziehen |
| `tumble` | Taumeln | Modelle drehen sich um eine zufällige Achse statt um ihre Hochachse |
| `materialPath` | Material | `.mat` relativ zu `Assets` |
| `materialValues` | Zeilen unter „Material“ | Liste aus `name` und `value`: Zahlen (`float`) eines Materials mit eigenem Shader, die nur dieser Emitter anders hat |

Im Editor stellt der Pfeil rechts in der Zeile um: **Konstant** oder **Zufall
zwischen zwei Werten**. In der Datei bleibt es Mitte und Abstand (`…Random`).

### Blend-Modes

- **Alpha:** deckt ab. Von hinten nach vorn sortiert.
- **Additiv:** addiert Licht, braucht keine Sortierung.
- **Vormultipliziert:** Die Bildfarbe ist schon mit der Deckkraft multipliziert.
  Helle Stellen ohne Deckkraft leuchten, dunkle mit Deckkraft verdecken: Feuer
  und Rauch in einem Bild. Sortiert.
- **Multiplizieren:** dunkelt ab oder tönt, Weiß ändert nichts. Sortiert.

### 3D-Modelle

Sie sind echte Körper und sehen von allen Seiten richtig aus: Schutzschild,
Energiekugel, Trümmer, Ringe.

- Ein Modell behält seine Maße aus der Datei, mal Partikelgröße (Breite und
  Tiefe `x`, Höhe `y`).
- Sie stehen mit der Drehung, die der Emitter bei ihrer Entstehung hatte; mit
  **Mitbewegen** drehen sie sich mit ihm. Mit **Strecken** zeigt ihre
  Vorwärtsachse (-Z) in Flugrichtung.
- Das Bild des Emitters liegt über den UV-Koordinaten auf der Oberfläche. Die
  Texturen in der Modelldatei werden nicht benutzt, sie gehören in ein Material.
- Ist das Material **doppelseitig**, scheint die Rückseite durch.

## Material

Ohne Material zeigt ein Emitter sein Bild (oder die weiche Scheibe) mal Farbe.
Ein Material kommt dazu:

- **Vorlagen `unlit`, `lit`, `pbr-lit`:** Basisfarbe, Emission, Alpha-Cutoff, UV und
  der Materialgraph. Hat das Material ein eigenes Bild und der Emitter keines,
  wird das Bild des Materials ohne die weiche Scheibe gezeigt.
- **Vorlage `custom`:** der eigene Fragment-Shader, siehe unten.

Ob die Szene das Partikel beleuchtet, entscheidet das **Material**, wie in Unity und
Unreal: `unlit` leuchtet mit seiner eigenen Farbe; `lit` und `pbr-lit` bekommen Licht,
Schatten und Spiegelungen mit Normal-Map, Metallic, Roughness und Occlusion; ein eigener
Shader bekommt Licht, wenn er `KromParticleLight` oder `KromParticleSurfaceLight` benutzt.
Der Haken **Beleuchtet** ist dann gesperrt und zeigt nur den Stand.

Den Blend-Mode und die weiche Kante bestimmt immer der **Emitter**.

### Nodes im Materialgraph

| Node | Wert | Auf Meshes |
|---|---|---|
| Partikel-Farbe | Farbe über die Lebensdauer mal Intensität. Mit diesem Node färbt der Emitter nicht noch einmal. | Weiß |
| Partikel-Alter | 0 = entstanden, 1 = vergeht | 0 |
| Partikel-Zufall | feste Zahl 0..1 je Partikel | 0 |
| Deckkraft | Farbe aus A, Deckkraft aus B | wirkt ebenso |

Auflösen am Ende der Lebensdauer: `Partikel-Alter` → `Invertieren` → B von
`Deckkraft`, dessen Ausgang an Base Color.

### Eigener Shader

```hlsl
#include "krom_particle.hlsl"

cbuffer PerMaterial : register(b2)
{
    float4 baseColorFactor;
    float  speed;            // Parameter der .mat, Zuordnung über den Namen
};

float4 main(KromParticleInput IN) : SV_TARGET
{
    const float4 image = KromParticleImage(IN);
    const float3 rgb = IN.color.rgb * image.rgb * baseColorFactor.rgb * KromParticleLight(IN);
    return KromParticleOutput(IN, rgb, IN.color.a * image.a * KromParticleSoftEdge(IN));
}
```

- `IN.color` Farbe über die Lebensdauer mal Intensität (linear), `IN.particle.x`
  Alter, `IN.particle.y` Zufallszahl, `timeData.x` Zeit in Sekunden.
- `IN.positionOS` Stelle auf dem Körper in seinen eigenen Achsen (Kugel: Abstand 0,5
  von der Mitte; Bild: -0,5..0,5). -Z ist die Vorwärtsachse des Emitters. So folgt
  z. B. ein Einschlag der Drehung des Effekts.
- Licht mit Glanz: vor dem `#include` `#define KROM_PARTICLE_SURFACE` setzen und
  `KromParticleSurfaceLight` benutzen (belegt zusätzlich t6), die Normale kommt aus
  `KromParticleNormal`.
- `KromParticleImage` Bild des Emitters, `KromParticleSoftEdge` weiche Kante,
  `KromParticleLight` Licht der Szene.
- Mit `KromParticleOutput` enden: Es bereitet das Ergebnis für **Multiplizieren** auf.
  Bei **Vormultipliziert** muss der Shader die Farbe selbst mit der Deckkraft
  multiplizieren.
- Belegte und freie Register stehen am Anfang von `shaders/krom_particle.hlsl`.
- Der Vertex-Shader des Materials wird nicht benutzt.
- Eine gespeicherte Änderung am Shader oder Material erscheint nach etwa einer
  halben Sekunde. Bei einem Fehler zeigt der Emitter sein normales Aussehen; die
  Meldung steht im Inspector (Tooltip) und in der Konsole.

## Grenzen

- Clear Coat und Box-Projektion wirken auf Partikel nicht.
- Modelle sind durchscheinend wie alle Partikel: Sie werfen keinen
  Schatten, spiegeln sich nicht und schreiben keine Tiefe. Bei verschachtelten
  Modellen können Teile in falscher Reihenfolge erscheinen.
- Lichter, deren Schatten per Raytracing entsteht, werfen keinen Schatten auf
  Partikel (sie haben keine Schattenkarte).
- Globales Licht aus dem Bild (GI) erreicht Partikel nicht, nur Himmel und Probes.
- Shader werden beim ersten Gebrauch übersetzt.
