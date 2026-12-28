// Screen probes own primary visibility, ray placement and reconstruction.
// DDGI provides a prior only at poorly sampled diffuse ray hits.
float3 DdgiHitCache(float3 world, float3 n, float3 indirect, uint samples);
#define SC_GATHER_HIT_CACHE DdgiHitCache
#define SC_GATHER_RAYS 1
#include "surface_cache_gather.hlsl"

KROM_BUFFER_SRV(StructuredBuffer<uint4>, field, 4);
#include "ddgi_grid.hlsl"

float3 DdgiHitCache(float3 world, float3 n, float3 indirect, uint samples)
{
    const float missing = 1.0f - smoothstep(0.0f, SC_CONFIDENT_SAMPLES, float(samples));
    [branch] if (missing <= 0.0f) return indirect;
    const float3 biased = world + (0.25f / DDGI_DENSITY) * n;
    const float3 grid = abs(biased - GridCentre()) / BaseSpacing;
    const float reach = max(max(grid.x, grid.z), grid.y * (7.0f / 3.0f));
    [branch] if (reach >= 7.0f) return indirect;
    const float3 coord = (biased - Offset) / Spacing;
    const int3 corner = int3(floor(coord));
    const float3 f = frac(coord);
    float4 sum = 0.0f;
    [loop] for (uint j = 0u; j < 8u; ++j)
    {
        const int3 side = int3(j & 1u, (j >> 1u) & 1u, j >> 2u);
        const int3 cell = corner + side;
        const uint base = Address(cell);
        const uint4 key = field[base];
        if (any(asint(key.xyz) != cell) || key.w < 2u) continue;
        const float3 delta = biased - (float3(cell) * Spacing + Offset);
        const float3 w = lerp(1.0f - f, f, float3(side));
        float weight = w.x * w.y * w.z * smoothstep(0.0f, 0.24f / DDGI_DENSITY, 0.25f / DDGI_DENSITY - dot(delta, n));
        const float visible = Visibility(base, delta, length(delta));
        weight *= visible * visible * smoothstep(1.0f, 8.0f, float(key.w));
        sum += float4(ReadIrradiance(base, n), 1.0f) * weight;
    }
    // Fade unreliable neighbourhoods out rather than amplifying a lone tap.
    const float confidence = smoothstep(0.05f, 0.50f, sum.a) * (1.0f - smoothstep(5.8f, 7.0f, reach));
    return lerp(indirect, sum.rgb / max(sum.a, 1e-6f), missing * confidence);
}
