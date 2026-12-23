#ifndef KROM_NORMAL_MAP_HLSL
#define KROM_NORMAL_MAP_HLSL

// BC5 stores only tangent X and Y. Recover Z before normalizing or
// applying strength, otherwise the missing blue channel shrinks the slope.
float3 KromDecodeNormal(float4 encoded)
{
#ifdef KROM_NORMALMAP_BC5
    const float2 xy = encoded.rg * 2.0f - 1.0f;
    return float3(xy, sqrt(saturate(1.0f - dot(xy, xy))));
#else
    return encoded.xyz * 2.0f - 1.0f;
#endif
}

#endif
