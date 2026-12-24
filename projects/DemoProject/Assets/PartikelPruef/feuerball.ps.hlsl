// Feuerwolken aus FX_Feuerball.shader (Firestorm): Jedes Partikel zeigt einen
// zufaelligen Ausschnitt aus dem Inneren des Balls, am Rand und mit dem Alter
// brennen die dunklen Stellen zuerst weg. Die Farben kommen aus dem Bild.
// Zwischen zwei Einzelbildern wandert der Inhalt mit (bildfolge.hlsl).
// Am Emitter: Mischmodus Vormultipliziert, 8 x 4 Bilder, weiche Bildwechsel an.
#include "krom_particle.hlsl"

cbuffer PerMaterial : register(b2) { float4 baseColorFactor; };

static const float2 kGrid      = float2(8.0f, 4.0f);
static const float  kIntensity = 0.30f;
static const float  kOpacity   = 1.0f;
static const float  kPart      = 0.62f;
static const float  kSpread    = 0.16f;
static const float  kBlur      = 0.2f;
static const float  kEdge      = 0.8f;
static const float  kTorn      = 0.8f;

float Deckkraft(float a) { return a; }

#include "bildfolge.hlsl"

float3 FrameInside(float2 corner, float2 inside, float2 dx, float2 dy)
{
    const float4 c = tParticleImage.SampleGrad(sClamp, corner + inside / kGrid, dx, dy);
    return c.rgb * c.a;
}

float4 main(KromParticleInput IN) : SV_TARGET
{
    const float2 p = IN.texCoord - 0.5f;
    const float age = saturate(IN.particle.x);
    const float2 random = float2(IN.particle.y, frac(IN.particle.y * 57.31f));

    const float2 inside = 0.5f + p * kPart + (random - 0.5f) * kSpread;
    const float2 dx = ddx(IN.imageUV) * kPart * exp2(kBlur);
    const float2 dy = ddy(IN.imageUV) * kPart * exp2(kBlur);
    // The middle of each frame: its cell is certain there, unlike at the edges.
    const float2 toMiddle = (0.5f - IN.texCoord) / kGrid;
    const float2 corner0 = floor((IN.imageUV + toMiddle) * kGrid) / kGrid;
    const float2 corner1 = floor((IN.nextImage.xy + toMiddle) * kGrid) / kGrid;
    const float share = saturate(IN.nextImage.z);
    float3 f = FrameInside(corner0, inside, dx, dy);
    [branch]
    if (share > 0.0f && IN.color.a > 0.002f)
    {
        uint width, height;
        tParticleImage.GetDimensions(width, height);
        float2 unused;
        const float2 way = Bewegung(corner0, corner1, 1.0f / kGrid, 0.5f / float2(width, height), inside, unused);
        f = lerp(FrameInside(corner0, inside - way * share, dx, dy),
                 FrameInside(corner1, inside + way * (1.0f - share), dx, dy), share);
    }
    const float bright = saturate(dot(f, float3(0.45f, 0.45f, 0.1f)) * 1.1f);

    float dense = saturate(1.0f - length(p) * 2.0f);
    dense *= lerp(1.1f, 0.45f + 1.25f * sqrt(bright), kTorn);
    const float threshold = lerp(0.12f * kTorn, lerp(0.1f, 0.75f, kTorn), age * age);
    float a = smoothstep(threshold, threshold + kEdge, dense);

    const float3 rgb = f * kIntensity * IN.color.rgb * baseColorFactor.rgb;

    a *= IN.color.a * KromParticleSoftEdge(IN);
    return float4(rgb * a, a * kOpacity);
}
