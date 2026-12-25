// Treffer auf einem Schutzschild: eine Kugel aus Waben. Die Kugel ist wie ein Fussball in 20 Dreiecke geteilt, auf
// jedem liegt das Wabenbild ohne Verzerrung und ohne Naht. Vom Einschlag laeuft
// eine Welle ueber die Kugel und laesst die Waben einzeln aufleuchten.
// Der Einschlag liegt in der Vorwaertsrichtung (-Z) des Emitters: Effekt drehen, Treffer wandert.
// Am Emitter: Zeigt Kugel, Additiv, Wabenbild als Textur. Material doppelseitig.
#include "krom_particle.hlsl"

static const float3 kHit   = float3(0.0f, 0.0f, -1.0f);     // Richtung des Einschlags in den Achsen des Emitters
static const float  kCells = 6.0f;                         // Waben je Dreieckskante (ganze Zahl)

// Wabenbild: Mitte einer Wabe und Schritte zu zwei Nachbarn.
static const float2 kCellCenter = float2(0.0625f, 0.1f);
static const float2 kCellRight  = float2(0.125f, 0.0f);
static const float2 kCellDown   = float2(0.0625f, 0.1f);

static const float kA = 0.5257311f, kB = 0.8506508f;
static const float3 kCorners[12] = {
    float3(0, kA, kB), float3(0, -kA, kB), float3(0, kA, -kB), float3(0, -kA, -kB),
    float3(kA, kB, 0), float3(-kA, kB, 0), float3(kA, -kB, 0), float3(-kA, -kB, 0),
    float3(kB, 0, kA), float3(kB, 0, -kA), float3(-kB, 0, kA), float3(-kB, 0, -kA) };

// Welle, Nachleuchten und Blitz in diesem Winkel vom Einschlag.
float3 Wave(float angle, float age)
{
    const float behind = 3.6f * (1.0f - (1.0f - age) * (1.0f - age)) - angle;
    return float3(saturate(1.0f - abs(behind) * 3.0f),
                  behind > 0.0f ? exp(-behind * 1.8f) : 0.0f,
                  exp(-angle * angle * 9.0f) * saturate(1.0f - age * 2.5f));
}

// n = Richtung von der Mitte aus, size = Bildpunkt gemessen am Kugelradius.
float Shield(float3 n, float size, float age)
{
    // Die drei naechsten Ecken sind die des Dreiecks unter n.
    float3 a = kCorners[0], b = a, c = a;
    float da = -2.0f, db = -2.0f, dc = -2.0f;
    [unroll]
    for (int i = 0; i < 12; ++i)
    {
        const float3 v = kCorners[i];
        const float d = dot(n, v);
        if (d > da)      { c = b; dc = db; b = a; db = da; a = v; da = d; }
        else if (d > db) { c = b; dc = db; b = v; db = d; }
        else if (d > dc) { c = v; dc = d; }
    }
    float3 w = abs(float3(dot(n, cross(b, c)), dot(n, cross(c, a)), dot(n, cross(a, b))));
    w *= kCells / max(w.x + w.y + w.z, 1e-5f);

    const float2 uv = kCellCenter + w.y * kCellRight + w.z * kCellDown;
    const float grad = size * kCells * 0.12f;
    const float line_ = tParticleImage.SampleGrad(sLinear, uv, float2(grad, 0.0f), float2(0.0f, grad)).r;

    // Mitte der Wabe: so leuchtet jede als Ganzes.
    float3 cell = round(w);
    const float3 off = abs(cell - w);
    if (off.x > off.y && off.x > off.z) cell.x = kCells - cell.y - cell.z;
    else if (off.y > off.z)             cell.y = kCells - cell.x - cell.z;
    else                                cell.z = kCells - cell.x - cell.y;
    const float3 center = normalize(a * cell.x + b * cell.y + c * cell.z);

    const float3 hit = normalize(kHit);
    const float3 here = Wave(acos(clamp(dot(n, hit), -1.0f, 1.0f)), age);
    const float3 whole = Wave(acos(clamp(dot(center, hit), -1.0f, 1.0f)), age);
    return line_ * (0.14f + 0.5f * here.y + 0.9f * here.x) + 0.30f * whole.x + 0.07f * whole.y + 0.5f * whole.z;
}

float4 main(KromParticleInput IN) : SV_TARGET
{
    const float3 n = normalize(IN.positionOS);
    const float3 toCamera = normalize(cameraPositionWS.xyz - IN.positionWS);
    const float facing = dot(normalize(IN.normalWS), toCamera);   // unter 0: Rueckseite, scheint durch
    const float depth = abs(facing);
    const float size = max(length(ddx(n)), length(ddy(n)));
    const float age = saturate(IN.particle.x);

    float a = Shield(n, size, age);
    a = facing > 0.0f ? a + pow(1.0f - depth, 3.0f) * 0.4f : a * 0.22f;
    a *= saturate(depth * depth / max(fwidth(facing * facing), 1e-5f));   // glatter Umriss
    a *= 0.8f * saturate(age * 25.0f) * (1.0f - age * age);               // blitzt auf, klingt aus
    return KromParticleOutput(IN, IN.color.rgb, IN.color.a * saturate(a) * KromParticleSoftEdge(IN));
}
