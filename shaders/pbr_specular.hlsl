#ifndef KROM_PBR_SPECULAR
#define KROM_PBR_SPECULAR

// Unreal-style dielectric reflectance: Specular 0.5 is F0 0.04; 1 is 0.08.
// Metals keep their albedo-derived F0 and grazing reflectance.
float3 KromSpecularF0(float3 albedoValue, float metallic, float specular)
{
    return lerp((0.08f * saturate(specular)).xxx, albedoValue, metallic);
}

float KromSpecularF90(float metallic, float specular)
{
    // Suppress the grazing lobe as reflectance tends to zero. F0 alone does not
    // turn Schlick Fresnel off, nor the additive bias in the split-sum BRDF LUT.
    return lerp(saturate(4.0f * specular), 1.0f, metallic);
}

// GGX distribution. 1 - NoH^2 is taken as |N x H|^2: near the peak of a smooth
// surface the subtraction loses most of its digits. The floor only guards the
// division; it has to stay below PI * a^4 = 2e-11 at roughness 0.04, the smallest
// one used. At 1e-6 it cut off the lobe below roughness 0.154 (1 % left at 0.04).
float D_GGX(float3 N, float3 H, float NoH, float roughness)
{
    const float a = roughness * roughness;
    const float a2 = a * a;
    const float3 NxH = cross(N, H);
    const float sin2 = NoH > 0.0f ? dot(NxH, NxH) : 1.0f;
    const float d = NoH * NoH * a2 + sin2;
    return a2 / max(PI * d * d, 1e-12f);
}

// x^5 by multiplication: cheaper than pow, and no NaN when a dot product of two
// unit vectors rounds to slightly above 1.
float KromPow5(float x)
{
    const float x2 = x * x;
    return x2 * x2 * x;
}

float3 F_Schlick(float HoV, float3 F0, float F90)
{
    return F0 + (F90 - F0) * KromPow5(1.0f - HoV);
}

float3 F_SchlickRoughness(float NoV, float3 F0, float roughness, float F90)
{
    float3 inv = max(((1.0f - roughness) * F90).xxx, F0);
    return F0 + (inv - F0) * KromPow5(1.0f - NoV);
}

// The scene target is RGBA16F. The peak of a smooth highlight exceeds its largest
// value and would be stored as infinity, which bloom and TAA spread as NaN.
float3 KromSceneColor(float3 color)
{
    return min(color, 65504.0f);
}

#endif
