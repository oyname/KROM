# Partikel: Aussehen, Blend-Modes und Materialien

Gilt für den Emitter (`ParticleEmitterComponent`), im Partikel-Editor wie im
Inspector. Neue Felder stehen neutral: Effekte aus älteren Dateien sehen aus wie
vorher.

## Felder

| Feld in der Datei | Im Editor | Wirkung |
|---|---|---|
| `blendMode` | Mischmodus | `alpha`, `additive`, `premultiplied`, `multiply` |
| `sizeRandom` | Größe ± | ± Anteil der Größe (0..1) |
| `colorVariation` | Tönung ± | feste Tönung je Partikel zwischen Weiß und dieser Farbe (sRGB) |
| `startRotation`, `rotationRandom` | Startwinkel, Startwinkel ± | Grad, gegen den Uhrzeigersinn |
| `rotationSpeed`, `rotationSpeedRandom` | Drehtempo, Drehtempo ± | Grad pro Sekunde |
| `noiseStrength` | Turbulenz | Meter pro Sekunde, um die Partikel weich zur Seite schlenkern (in Unity „Noise“); 0 = aus |
| `noiseFrequency` | Schlenker pro m | klein = weite Bögen, groß = Zittern |
| `noiseScroll` | Fluss | wie schnell sich die Schlenker mit der Zeit ändern |
| `velocityStretch` | Strecken | Sekunden Flug, um die das Bild länger wird; 0 = aus. Gestreckte Partikel drehen sich nicht. |
| `localSpace` | Mitbewegen | vorhandene Partikel folgen Position und Drehung des Emitters |
| `softDistance` | Weiche Kante | Meter, auf denen das Partikel vor Boden und Wänden ausblendet |
| `startDelay` | Startverzögerung | Sekunden bis zum ersten Partikel, einmal nach dem Start; mit Vorwärmen ohne Wirkung |
| `frameBlend` | Überblenden | blendet jedes Einzelbild in das nächste über |
| `lit` | Beleuchtet | Sonne, Lampen, Schatten und Umgebungslicht färben das Partikel |
| `materialPath` | Material | `.mat` relativ zu `Assets` |

### Blend-Modes

- **Alpha:** deckt ab. Von hinten nach vorn sortiert.
- **Additiv:** addiert Licht, braucht keine Sortierung.
- **Vormultipliziert:** Die Bildfarbe ist schon mit der Deckkraft multipliziert.
  Helle Stellen ohne Deckkraft leuchten, dunkle mit Deckkraft verdecken: Feuer
  und Rauch in einem Bild. Sortiert.
- **Multiplizieren:** dunkelt ab oder tönt, Weiß ändert nichts. Sortiert.

## Material

Ohne Material zeigt ein Emitter sein Bild (oder die weiche Scheibe) mal Farbe.
Ein Material kommt dazu:

- **Vorlagen `unlit`, `lit`, `pbr-lit`:** Basisfarbe, Emission, Alpha-Cutoff, UV und
  der Materialgraph. Hat das Material ein eigenes Bild und der Emitter keines,
  wird das Bild des Materials ohne die weiche Scheibe gezeigt.
- **Vorlage `custom`:** der eigene Fragment-Shader, siehe unten.

Den Blend-Mode, die weiche Kante und das Licht bestimmt immer der **Emitter**.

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
- `KromParticleImage` Bild des Emitters, `KromParticleSoftEdge` weiche Kante,
  `KromParticleLight` Licht der Szene (Weiß, wenn der Emitter es nicht einschaltet).
- Mit `KromParticleOutput` enden: Es bereitet das Ergebnis für **Multiplizieren** auf.
  Bei **Vormultipliziert** muss der Shader die Farbe selbst mit der Deckkraft
  multiplizieren.
- Belegte und freie Register stehen am Anfang von `shaders/krom_particle.hlsl`.
- Der Vertex-Shader des Materials wird nicht benutzt.
- Eine gespeicherte Änderung am Shader oder Material erscheint nach etwa einer
  halben Sekunde. Bei einem Fehler zeigt der Emitter sein normales Aussehen; die
  Meldung steht im Inspector (Tooltip) und in der Konsole.

## Grenzen

- Metallic, Roughness, Occlusion und Normal-Map wirken auf Partikel nicht.
- Lichter, deren Schatten per Raytracing entsteht, werfen keinen Schatten auf
  Partikel (sie haben keine Schattenkarte).
- Globales Licht aus dem Bild (GI) erreicht Partikel nicht, nur Himmel und Probes.
- Shader werden beim ersten Gebrauch übersetzt.
