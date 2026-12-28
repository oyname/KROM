// Shared by the DDGI update, full-screen shading and screen probe hit cache.
// The caller declares the structured buffer field at its own binding.
static const int3 Dim = int3(16, 8, 16);
static const float3 Offset = float3(0.39f, 0.53f, 0.41f);
#ifdef DDGI_FORWARD_GRID
// Keep the lattice world-aligned. Only the set of resident cells follows
// the view, so overlapping cells retain their keys when the camera turns.
static const float MaxDistance = 2.5f;
static const float PeakFactor = 8.0f;
static const float3 Spacing = float3(1.25f, 1.0f, 1.25f);
float3 GridCentre()
{
    const float3 forward = normalize(cameraForwardWS.xyz);
    return cameraPositionWS.xyz + forward * (5.25f / max(ScProbeDistance(forward / Spacing), 1e-5f));
}
int3 GridMin() { return int3(round((GridCentre() - Offset) / Spacing - 0.5f * float3(Dim - 1))); }
#else
static const float MaxDistance = 2.0f;
static const float PeakFactor = 3.0f;
static const float3 Spacing = float3(1.0f, 1.0f, 1.0f);
int3 GridMin() { return int3(floor(cameraPositionWS.xyz - Offset)) - Dim / 2; }
#endif
uint Address(int3 cell)
{
    const uint3 p = uint3(cell) & uint3(Dim - 1);
    return 7u * (p.x + 16u * (p.y + 8u * p.z));
}

#ifndef DDGI_TRACE
float3 ReadIrradiance(uint base, float3 n)
{
    const uint display = 7u * 2048u + (base / 7u) * 6u;
    float3 sum = 0.0f;
    [unroll] for (uint i = 0; i < 3u; ++i)
        sum += n[i]*n[i] * asfloat(field[display + 2u*i + (n[i] < 0 ? 1u : 0u)].xyz);
    return sum;
}

float Visibility(uint base, float3 delta, float dist)
{
    float2 m = 0.0f;
    const float3 w = delta * delta / max(dist * dist, 1e-8f);
    [unroll] for (uint i = 0; i < 3u; ++i)
    {
        const uint v = field[base + 1u + 2u*i + (delta[i] < 0 ? 1u : 0u)].w;
        m += w[i] * float2(f16tof32(v), f16tof32(v >> 16u));
    }
    const float variance = max(0.02f, m.y - m.x*m.x);
    const float gap = max(0.0f, dist - m.x);
    const float p = variance / (variance + gap*gap);
    return p;
}

#endif
