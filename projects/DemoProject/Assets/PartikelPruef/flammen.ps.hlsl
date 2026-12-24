// Flammen aus FX_FlipbookFlamme.shader (FirstStrike), gleiche Formeln und Werte.
// Am Emitter: Mischmodus Vormultipliziert, 4 x 4 Bilder, weiche Bildwechsel an.
#include "krom_particle.hlsl"

cbuffer PerMaterial : register(b2) { float4 baseColorFactor; };   // Einfaerbung

static const float kIntensity  = 1.5f;    // Helligkeit
static const float kGlow       = 2.5f;    // Leuchten der hellen Stellen (Bloom)
static const float kKontrast   = 1.7f;    // dunkle Stellen durchsichtig
static const float kOpacity    = 0.75f;   // Deckkraft (0 = rein additiv)
static const float kBottomFade = 0.35f;   // weicher Fuss der Flamme

float4 Bild(float4 c)
{
    const float a = saturate((c.a - 0.03f) / 0.97f);   // Reste vom Freistellen weg
    return float4(c.rgb * a, a);                       // erst dann ueberblenden: keine bunten Raender
}

float4 main(KromParticleInput IN) : SV_TARGET
{
    const float2 dx = ddx(IN.imageUV), dy = ddy(IN.imageUV);
    const float4 c = lerp(Bild(tParticleImage.SampleGrad(sClamp, IN.imageUV, dx, dy)),
                          Bild(tParticleImage.SampleGrad(sClamp, IN.nextImage.xy, dx, dy)), saturate(IN.nextImage.z));

    // Fuss rund und weich (im Bild gerade abgeschnitten), Raender ausblenden.
    const float x = IN.texCoord.x - 0.5f;
    const float y = 1.0f - IN.texCoord.y;
    float maske = smoothstep(0.0f, kBottomFade, y - 0.045f - 1.2f * x * x);
    maske *= smoothstep(0.0f, 0.06f, 1.0f - y) * smoothstep(0.0f, 0.06f, 0.5f - abs(x));

    // Dunkler Qualm soll nicht als brauner Fleck stehen bleiben.
    const float hell = saturate(max(c.r, max(c.g, c.b)));
    const float sicht = pow(hell + 0.0001f, kKontrast - 1.0f);

    const float staerke = maske * IN.color.a * baseColorFactor.a * KromParticleSoftEdge(IN);
    float3 rgb = c.rgb * sicht * baseColorFactor.rgb * IN.color.rgb * kIntensity;
    rgb *= 1.0f + kGlow * dot(c.rgb, float3(0.3f, 0.6f, 0.1f));
    return float4(rgb * staerke, c.a * sicht * staerke * kOpacity);
}
