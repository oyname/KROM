// Fluessige Bildfolgen: Zwischen zwei Einzelbildern wird nicht nur ueberblendet.
// Der Shader sucht, wohin sich der Inhalt bewegt, verschiebt beide Bilder dorthin
// und mischt sie erst dann. Geht mit jeder Bildfolge, das Bild bleibt unveraendert.
// Harte Raender im Bild laufen weich aus.
// Am Emitter: "Crossfade" an. Mischmodus Vormultipliziert = leuchtende Flammen,
// alle anderen = Bild mal Farbe (mit Licht, wenn der Emitter beleuchtet ist).
#include "krom_particle.hlsl"

// Einstellbar im Material unter "Shader Parameters".
cbuffer PerMaterial : register(b2)
{
    float4 baseColorFactor;   // Einfaerbung
    float  edgeSoftness;      // weicher Rand: 0 = wie im Bild, 1 = sehr weich (nicht bei Flammen)
};

// Flammen (FX_FlipbookFlamme.shader aus FirstStrike).
static const float3 kFlammenFarbe = float3(1.0f, 0.9f, 0.75f);
static const float kIntensity  = 1.5f;    // Helligkeit
static const float kGlow       = 2.5f;    // Leuchten der hellen Stellen (Bloom)
static const float kKontrast   = 1.7f;    // dunkle Stellen durchsichtig
static const float kOpacity    = 0.75f;   // Deckkraft (0 = rein additiv)
static const float kBottomFade = 0.35f;   // weicher Fuss der Flamme

bool Flammen() { return particleBlendMode == KROM_PARTICLE_BLEND_PREMULTIPLIED; }

float Deckkraft(float a) { return Flammen() ? saturate((a - 0.03f) / 0.97f) : a; }   // Reste vom Freistellen weg

#include "bildfolge.hlsl"

// deckung: mittlere Deckkraft ringsum, an einer harten Kante etwa die Haelfte.
float WeicherRand(float deckung)
{
    const float s = saturate(edgeSoftness);
    return lerp(1.0f, smoothstep(0.5f * s, 0.4f + 0.65f * s, deckung), saturate(s * 4.0f));
}

// Das Bild zwischen den Einzelbildern, Farbe mal Deckkraft.
float4 Zwischenbild(KromParticleInput IN)
{
    uint breite, hoehe;
    tParticleImage.GetDimensions(breite, hoehe);
    const float2 rand = 0.5f / float2(breite, hoehe);
    // Groesse eines Einzelbildes in der Textur, aus dem Verlauf beider Koordinaten.
    const float2 bx = ddx(IN.imageUV), by = ddy(IN.imageUV), tx = ddx(IN.texCoord), ty = ddy(IN.texCoord);
    const float2 groesse = sqrt((bx * bx + by * by) / max(tx * tx + ty * ty, 1e-16f));
    const float2 p = IN.texCoord;
    const float2 ecke0 = IN.imageUV - p * groesse, ecke1 = IN.nextImage.xy - p * groesse;
    const float t = saturate(IN.nextImage.z);

    float4 c = Bild(ecke0, groesse, rand, p);
    [branch]
    if (IN.color.a > 0.002f)
    {
        float2 deckung;
        const float2 weg = Bewegung(ecke0, ecke1, groesse, rand, p, deckung);
        c = lerp(Bild(ecke0, groesse, rand, p - weg * t), Bild(ecke1, groesse, rand, p + weg * (1.0f - t)), t);
        if (!Flammen())   // die Flammen haben ihre eigene Maske
            c *= WeicherRand(lerp(deckung.x, deckung.y, t));
    }
    return c;
}

float4 FlammenFarbe(KromParticleInput IN, float4 c)
{
    // Fuss rund und weich (im Bild gerade abgeschnitten), Raender ausblenden.
    const float x = IN.texCoord.x - 0.5f;
    const float y = 1.0f - IN.texCoord.y;
    float maske = smoothstep(0.0f, kBottomFade, y - 0.045f - 1.2f * x * x);
    maske *= smoothstep(0.0f, 0.06f, 1.0f - y) * smoothstep(0.0f, 0.06f, 0.5f - abs(x));

    // Dunkler Qualm soll nicht als brauner Fleck stehen bleiben.
    const float hell = saturate(max(c.r, max(c.g, c.b)));
    const float sicht = pow(hell + 0.0001f, kKontrast - 1.0f);

    const float staerke = maske * IN.color.a * baseColorFactor.a * KromParticleSoftEdge(IN);
    float3 rgb = c.rgb * sicht * kFlammenFarbe * baseColorFactor.rgb * IN.color.rgb * kIntensity;
    rgb *= 1.0f + kGlow * dot(c.rgb, float3(0.3f, 0.6f, 0.1f));
    return float4(rgb * staerke, c.a * sicht * staerke * kOpacity);
}

float4 main(KromParticleInput IN) : SV_TARGET
{
    const float4 c = Zwischenbild(IN);
    float4 ergebnis;
    [branch]
    if (Flammen())
        ergebnis = FlammenFarbe(IN, c);
    else
    {
        float3 rgb = c.rgb / max(c.a, 1e-5f) * IN.color.rgb * baseColorFactor.rgb;
        [branch]
        if (IN.particle.w > 0.5f && IN.particle.w < 1.5f)   // Emitter beleuchtet
            rgb *= KromParticleLight(IN);
        ergebnis = KromParticleOutput(IN, rgb, c.a * IN.color.a * baseColorFactor.a * KromParticleSoftEdge(IN));
    }
    return ergebnis;
}
