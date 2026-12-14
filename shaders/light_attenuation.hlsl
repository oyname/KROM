// =============================================================================
// KROM Engine - shaders/light_attenuation.hlsl
// Distance and cone attenuation of the local lights (point, spot), shared by
// all lit shaders and the surface cache so that direct light and GI agree.
// As in Filament (Lagarde/de Rousiers 2014, "Moving Frostbite to PBR"):
//   distance: inverse square law, windowed by (1 - (d/r)^4)^2 so that it
//             reaches zero at the range without darkening the inner part
//             (the former (1 - d/r)^2 already cut 75 % at half the range);
//   cone:     linear between outer and inner angle, then squared, which
//             matches the perceived smooth falloff of a real spot.
// =============================================================================
#ifndef KROM_LIGHT_ATTENUATION_HLSL
#define KROM_LIGHT_ATTENUATION_HLSL

float KromDistanceAttenuation(float dist, float range)
{
    const float r = max(range, 0.001f);
    const float ratio2 = (dist * dist) / (r * r);
    const float window = saturate(1.0f - ratio2 * ratio2);
    return (window * window) / max(dist * dist, 1e-4f);
}

float KromSpotAttenuation(float3 L, float3 spotDir, float cosInner, float cosOuter)
{
    const float cosAngle = dot(-L, spotDir);
    const float t = saturate((cosAngle - cosOuter) / max(cosInner - cosOuter, 1e-4f));
    return t * t;
}

#endif
