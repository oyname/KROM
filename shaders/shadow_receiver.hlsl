#ifndef KROM_SHADOW_RECEIVER_HLSL
#define KROM_SHADOW_RECEIVER_HLSL

// Shared by Lit, PBR and Forward+.

// Depth gradient per UV from the screen steps of the UV (dx, dy) and of the depth
// (dz). UV axes need not match screen axes; 0 when the UV does not span an area.
float2 KromSolveShadowGradient(float2 dx, float2 dy, float2 dz)
{
    const float det = dx.x * dy.y - dx.y * dy.x;
    const float scale = max(length(dx) * length(dy), 1e-20f);
    if (abs(det) <= 1e-5f * scale)
        return float2(0.0f, 0.0f);
    return float2(dy.y * dz.x - dx.y * dz.y,
                  dx.x * dz.y - dy.x * dz.x) / det;
}

// Receiver-plane depth gradient (depth change per atlas UV) for one shadow view.
// Computed analytically from the screen derivatives of the world position
// (gKromShadowDpdx/Dpdy, taken once at the top of main) instead of ddx/ddy of
// the shadow coordinates: neighbouring pixels may use different cascades, and
// derivatives across that seam (or inside the per-pixel sampling loop) are wrong.
static float2 gKromShadowGradient = float2(0.0f, 0.0f);
static float3 gKromShadowDpdx = float3(0.0f, 0.0f, 0.0f);
static float3 gKromShadowDpdy = float3(0.0f, 0.0f, 0.0f);

float2 KromShadowGradientFor(float4 positionLightCS, float4x4 shadowVP, float4 atlasRect)
{
    const float w = abs(positionLightCS.w) > 1e-6f ? positionLightCS.w : 1e-6f;
    const float3 ndc = positionLightCS.xyz / w;
    const float4 cx = mul(shadowVP, float4(gKromShadowDpdx, 0.0f));
    const float4 cy = mul(shadowVP, float4(gKromShadowDpdy, 0.0f));
    const float3 ndcDx = (cx.xyz - ndc * cx.w) / w;
    const float3 ndcDy = (cy.xyz - ndc * cy.w) / w;
    const float2 dx = float2(0.5f * ndcDx.x * atlasRect.z, -0.5f * ndcDx.y * atlasRect.w);
    const float2 dy = float2(0.5f * ndcDy.x * atlasRect.z, -0.5f * ndcDy.y * atlasRect.w);
    const float2 dz = float2(ndcDx.z, ndcDy.z);
    return KromSolveShadowGradient(dx, dy, dz);
}

float KromShadowReceiverBias(float biasValue, float4x4 shadowVP)
{
    // Orthographic (directional) bias is in world units, independent of the
    // cascade depth span. Perspective lights retain their depth-buffer bias.
    const float3 wRow = float3(shadowVP[3][0], shadowVP[3][1], shadowVP[3][2]);
    if (dot(wRow, wRow) < 1e-12f)
    {
        const float3 zRow = float3(shadowVP[2][0], shadowVP[2][1], shadowVP[2][2]);
        return max(biasValue * length(zRow), 1e-7f);
    }
    return max(biasValue, 0.00005f);
}

// Largest shift of a filter tap's reference depth along the receiver plane per
// texel of tap distance, in shadow-map depth: kKromShadowPlaneLimitTexels
// texels (world size at the receiver) along the light axis, i.e. surfaces up to
// about 27 degrees from the light direction keep their full plane term. It grows with
// 1 / tan(angle between surface and light); without a limit a wall almost
// parallel to the light moves the reference depth further than the occluder in
// front of it is thick, and its filter taps read past that occluder (light
// leak). SampleShadowAtlas sets the limit per shadow view before filtering.
static const float kKromShadowPlaneLimitTexels = 2.0f;
static float gKromShadowPlaneLimit = 1e30f;

float KromShadowPlaneLimit(float4x4 shadowVP, float tileTexels, float depthNdc)
{
    const float3 xRow = float3(shadowVP[0][0], shadowVP[0][1], shadowVP[0][2]);
    const float3 zRow = float3(shadowVP[2][0], shadowVP[2][1], shadowVP[2][2]);
    const float3 wRow = float3(shadowVP[3][0], shadowVP[3][1], shadowVP[3][2]);
    const float wLen = length(wRow);
    // Depth per world unit along the light axis times the world size of one
    // texel; for perspective views the distance to the light cancels out.
    const float depthPerTexel = wLen < 1e-6f
        ? length(zRow)
        : abs(dot(zRow, wRow) / wLen - depthNdc * wLen);
    return kKromShadowPlaneLimitTexels * 2.0f * depthPerTexel / max(length(xRow) * tileTexels, 1e-6f);
}

// Receiver-plane depth change of a filter tap at uvOffset, limited. The limit
// is a slope: gKromShadowPlaneLimit per texel of distance from the receiver
// (at least one texel). A fixed limit cut off the outer taps of the 5x5 and 7x7
// kernels (2 to 3.5 texels out) already on walls at an ordinary angle to the
// light; those taps then compared against a depth too close to the light and
// shadowed the lit wall in part, in stripes along the shadow-map texels that
// moved with the cascade when the camera moved.
float KromShadowPlaneTerm(float2 dDepth_dUV, float2 uvOffset, float texelSize)
{
    const float offsetTexels = length(uvOffset) / max(texelSize, 1e-8f);
    const float limit = gKromShadowPlaneLimit * max(offsetTexels, 1.0f);
    return clamp(dot(dDepth_dUV, uvOffset), -limit, limit);
}

#endif // KROM_SHADOW_RECEIVER_HLSL
