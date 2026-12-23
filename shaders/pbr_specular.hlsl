#ifndef KROM_PBR_SPECULAR
#define KROM_PBR_SPECULAR

// Both the base and clear coat use perceptual roughness >= 0.04.
// Keep alpha^2 separate at the peak: clamping the squared denominator
// flattens the lobe and makes smoother surfaces dimmer below r = 0.154.
float D_GGX(float NoH, float roughness)
{
    const float alpha = max(roughness * roughness, 0.04f * 0.04f);
    const float a2 = alpha * alpha;
    const float h = saturate(NoH);
    const float d = max(a2, (1.0f - h * h) + h * h * a2);
    return a2 / (PI * d * d);
}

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

#endif
