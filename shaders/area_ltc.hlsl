#ifndef KROM_AREA_LTC_HLSL
#define KROM_AREA_LTC_HLSL

// One-sided rectangle, local -Z. The two half edges retain roll and size.
// The polygon integral already includes distance falloff. Only apply the
// range window here (same bounding sphere as Forward+).
struct KromRect
{
    float3 c, x, y;
    float window;
};

KromRect KromAreaRect(float3 toCenter, float4 axes, float3 sizeRange, float beam)
{
    KromRect r;
    r.c = toCenter;
    r.x = axes.xyz;
    r.y = float3(sizeRange.xy, axes.w);
    float d2 = dot(r.c, r.c) / max(sizeRange.z * sizeRange.z, 1e-6f);
    float fade = saturate(1.0f - d2 * d2);
    r.window = dot(cross(r.x, r.y), r.c) > 0.0f ? fade * fade : 0.0f;
    // A rectangular beam is clipped in panel space, independent of the
    // observer. Feather each pair of edges separately to keep the corners.
    if (beam > 1.0f && r.window > 0.0f)
    {
        // Project the opening between the four barn doors onto the emitter
        // from the receiver. Integrate only the rectangle still visible.
        uint code = (uint)beam;
        float angle = float((code >> 14u) - 1u) * 0.001745329252f;
        float blade = float(code & 16383u) * 0.001f;
        // Blend the final degrees into the fully open stop.
        blade *= 1.0f - smoothstep(radians(85.0f), radians(88.0f), angle);
        float2 halfSize = float2(length(r.x), length(r.y));
        float distanceZ = dot(cross(r.x,r.y), r.c) / (halfSize.x * halfSize.y);
        float t = min(blade * cos(angle) / distanceZ, 1.0f);
        float2 aperture = 1.0f + (t * distanceZ * tan(angle)) / halfSize;
        float2 shift = t * float2(dot(r.c,r.x),dot(r.c,r.y)) / (halfSize * halfSize);
        float2 lo = max(-1.0f, (shift - aperture) / max(1.0f - t, 1e-6f));
        float2 hi = min( 1.0f, (shift + aperture) / max(1.0f - t, 1e-6f));
        if (any(hi <= lo))
            r.window = 0.0f;
        else
        {
            float2 centre = 0.5f * (hi + lo);
            r.c += centre.x * r.x + centre.y * r.y;
            r.x *= 0.5f * (hi.x - lo.x);
            r.y *= 0.5f * (hi.y - lo.y);
        }
    }
    else if (beam >= 0.0f && beam <= 1.0f)
    {
        float2 uv = abs(float2(dot(r.c,r.x),dot(r.c,r.y))) /
                    max(float2(dot(r.x,r.x),dot(r.y,r.y)), 1e-10f);
        float2 edge = smoothstep(0.0f, max(beam,0.001f), 1.0f - uv);
        r.window *= edge.x * edge.y;
    }
    return r;
}

// Projected solid angle / pi (Heitz et al., SIGGRAPH 2016). Integrate
// oriented great-circle arcs. Clip crossing edges before normalizing, then
// close the polygon with the arc from the exit to the entry on the horizon.
float KromArc(float3 a, float3 b, float3 n)
{
    float3 axis = cross(a, b);
    float s = max(length(axis), 1e-18f);
    return dot(axis, n) * (atan2(s, dot(a, b)) / s);
}

float KromClippedArc(float3 a, float3 b, float3 n, inout float3 enter, inout float3 leave)
{
    float da = dot(a, n), db = dot(b, n);
    if (da <= 0.0f && db <= 0.0f) return 0.0f;
    if ((da > 0.0f) != (db > 0.0f))
    {
        float3 h = (da * b - db * a) / (da - db);
        if (da > 0.0f) { leave = h; b = h; }
        else           { enter = h; a = h; }
    }
    return KromArc(a, b, n);
}

float KromCosineIntegral(float3 c, float3 x, float3 y, float3 n)
{
    float3 a = c - x - y, b = c + x - y, d = c - x + y, e = c + x + y;
    float3 enter = 0.0f, leave = 0.0f;
    float sum = KromClippedArc(a, b, n, enter, leave);
    sum += KromClippedArc(b, e, n, enter, leave);
    sum += KromClippedArc(e, d, n, enter, leave);
    sum += KromClippedArc(d, a, n, enter, leave);
    sum += KromArc(leave, enter, n);
    return saturate(sum * 0.15915494309f);
}

float KromAreaDiffuse(KromRect r, float3 n)
{
    if (r.window <= 0.0f) return 0.0f;
    return r.window * KromCosineIntegral(r.c, r.x, r.y, n);
}

// Analytic LTC approximation. Linearizing reflection of GGX slopes near
// the mirror direction gives half widths 2*alpha and 2*alpha*NoV. Broaden
// the transverse axis at grazing angles and relax to cosine at high alpha.
// No stochastic samples, per-device lookup textures or extra bindings.
float3 KromAreaSpecular(KromRect r, float3 n, float3 v, float roughness, float3 f0, float f90)
{
    if (r.window <= 0.0f || dot(n,r.c) + abs(dot(n,r.x)) + abs(dot(n,r.y)) <= 0.0f)
        return 0.0f;
    float nv = saturate(dot(n,v));
    float alpha = max(roughness * roughness, 0.0016f);
    float3 tangent = v - n * dot(v,n);
    if (dot(tangent,tangent) < 1e-8f)
        tangent = cross(n, abs(n.z) < 0.9f ? float3(0,0,1) : float3(0,1,0));
    tangent = normalize(tangent);
    float3 bitangent = cross(n,tangent);
    float3 axis = normalize(n * max(nv, alpha) - tangent * sqrt(saturate(1.0f-nv*nv)) * (1.0f-alpha));
    float width = 2.0f * alpha / (1.0f + alpha * alpha);
    float transverse = sqrt(lerp(nv*nv, 1.0f, alpha));
    // Keep the receiver horizon at z=0. Scaling the last row this way
    // preserves the width at the lobe centre and clips grazing panels smoothly.
    float3x3 inverseM = float3x3(cross(bitangent,axis), bitangent / transverse,
                                 n * (width / max(dot(n,axis), 1e-4f)));
    float integral = KromCosineIntegral(mul(inverseM,r.c), mul(inverseM,r.x), mul(inverseM,r.y), float3(0,0,1));
    float3 fresnel = lerp(f0, f90.xxx, pow(1.0f - nv, 5.0f) * (1.0f - alpha));
    return fresnel * (integral * r.window / (1.0f + 2.25f * alpha * alpha));
}

#endif
