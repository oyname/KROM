// =============================================================================
// KROM Engine - shaders/shadow_penumbra_code.hlsl
// What the shadow mask pass tells its denoiser per pixel and channel: which
// soft ray-traced light the channel holds there (lights apart share a channel)
// and how wide its penumbra is. One whole number, exact in a half float:
//   0               no soft ray-traced light here
//   id * 256 + 1    soft light, width unknown (no hit)
//   id * 256 + 2..  width on a log scale, 2^-10 to 2^6 world units
// =============================================================================
#ifndef KROM_SHADOW_PENUMBRA_CODE_HLSL
#define KROM_SHADOW_PENUMBRA_CODE_HLSL

float KromEncodePenumbra(float lightId, float width)
{
    const float level = width > 0.0f ? 2.0f + floor(saturate((log2(width) + 10.0f) / 16.0f) * 253.0f + 0.5f) : 1.0f;
    return lightId * 256.0f + level;
}

// World units, 0 without a known width.
float4 KromPenumbraWidth(float4 code)
{
    const float4 level = code - floor(code / 256.0f) * 256.0f;
    return exp2((level - 2.0f) / 253.0f * 16.0f - 10.0f) * float4(level > 1.5f);
}

float4 KromPenumbraLight(float4 code)
{
    return floor(code / 256.0f);
}

// 1 per channel where both pixels hold the same soft light.
float4 KromSamePenumbraLight(float4 a, float4 b)
{
    return float4(a > 0.5f) * float4(b > 0.5f) * float4(KromPenumbraLight(a) == KromPenumbraLight(b));
}

// History of the resolve pass, per channel: the light it holds (id as above,
// 0..7) and the frames gathered, 0 = none, up to KROM_SHADOW_HISTORY_FULL.
// Six bits each: one whole number below 2^24, exact in a 32 bit float.
static const float KROM_SHADOW_HISTORY_FULL = 7.0f;

float KromPackShadowHistory(float4 lightId, float4 frames)
{
    return dot(lightId * 8.0f + frames, float4(1.0f, 64.0f, 4096.0f, 262144.0f));
}

void KromUnpackShadowHistory(float packed, out float4 lightId, out float4 frames)
{
    const uint4 bits = (uint(packed).xxxx >> uint4(0u, 6u, 12u, 18u)) & 63u;
    lightId = float4(bits >> 3u);
    frames = float4(bits & 7u);
}

#endif // KROM_SHADOW_PENUMBRA_CODE_HLSL
