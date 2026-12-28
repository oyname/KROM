// =============================================================================
// KROM Engine - shaders/lit.ps.hlsl
// Pixel Shader: Lit (HLSL)
// Gemeinsamer Shadow-Vertrag fuer DX11 / Vulkan / spaeter DX12.
// =============================================================================

Texture2D                 albedo      : register(t0);
Texture2D                 normalMap   : register(t1);
Texture2D                 emissive    : register(t3);
Texture2D                 contactShadowTex : register(t20);
Texture2D                 shadowMap   : register(t4);

SamplerState             sLinear      : register(s0);
SamplerState             sPoint       : register(s2);
SamplerComparisonState   shadowSampler: register(s3);

struct GpuLightData
{
    float4 positionWS;
    float4 directionWS;
    float4 colorIntensity;
    float4 params;
};

cbuffer PerFrame : register(b0)
{
    float4x4     viewMatrix;
    float4x4     projMatrix;
    float4x4     viewProjMatrix;
    float4x4     invViewProjMatrix;
    float4       cameraPositionWS;
    float4       cameraForwardWS;
    float4       screenSize;
    float4       timeData;
    float4       ambientColor;
    uint         lightCount;
    uint         shadowCascadeCount;
    float        nearPlane;
    float        farPlane;
    GpuLightData lights[7];
    float4x4     shadowViewProj;
    float        iblPrefilterLevels;
    float        shadowBias;
    float        shadowNormalBias;
    float        shadowStrength;
    float        shadowTexelSize;
    uint         debugFlags;
    uint         shadowFilterMode;
    float        _shadowPad;
    float4       shadowLightMeta[4];
    float4       shadowLightExtra[4];
    float4       shadowViewRect[16];
    float4x4     shadowViewProjArray[16];
    uint         shadowLightCount;
    uint         shadowViewCount;
    float2       _shadowArrayPad;
    float4       featureParams[24]; // add-on parameter blocks (FrameConstants::featureParams)
};

cbuffer PerMaterial : register(b2)
{
    float4 baseColorFactor;
    float4 emissiveFactor;
    float  metallicFactor;
    float  roughnessFactor;
    float  normalStrength;
    float  occlusionStrength;
    float  opacityFactor;
    float  alphaCutoff;
    int    materialFeatureMask;
    float  materialModel;
#ifdef KROM_MATERIAL_GRAPH
    float4 graphOutputs;
    float4 graphNodes[16];
    float4 graphUV[8];
#endif
};

struct PSInput
{
    float4 positionCS      : SV_POSITION;
    float3 positionWS      : TEXCOORD1;
    float3 normalWS        : TEXCOORD2;
    float2 texCoord        : TEXCOORD0;
    float4 tangentWS       : TEXCOORD4;
};

static const uint DBG_DISABLE_SHADOWS = 1u << 2;
static const uint DBG_VIEW_CONTACT_SHADOW    = 1u << 22;
static const uint DBG_DISABLE_CONTACT_SHADOW = 1u << 23;
static const uint DBG_VIEW_NORMALS    = 1u << 8;
static const uint DBG_VIEW_NOL        = 1u << 9;
static const uint DBG_VIEW_SHADOW     = 1u << 13;

float3 SafeNormalize(float3 v)
{
    float len2 = dot(v, v);
    return (len2 > 1e-12f) ? (v * rsqrt(len2)) : float3(0.0f, 0.0f, 1.0f);
}

#include "contact_visibility.hlsl"
#include "normal_map.hlsl"
#include "pbr_material_graph.hlsl"

float3 SampleNormal(float2 uv, float3 baseNormalWS, float4 tangentWS, float3 positionWS)
{
    float3 result = baseNormalWS;
#if defined(KROM_NORMAL_MAP) || defined(KROM_MATERIAL_GRAPH)
    float3 mapN;
#ifdef KROM_MATERIAL_GRAPH
    if (KromGraphHasNormal())
        mapN = KromGraphNormalStrength(KromGraphNormal(), normalStrength);   // negative: OpenGL maps
    else
#endif
    {
#ifdef KROM_NORMAL_MAP
        mapN = SafeNormalize(KromDecodeNormal(normalMap.Sample(sLinear, uv)));
        mapN.xy *= float2(abs(normalStrength), normalStrength);   // negative: OpenGL map, green up
        mapN.z = sqrt(saturate(1.0f - dot(mapN.xy, mapN.xy)));
        mapN = SafeNormalize(mapN);
#else
        return baseNormalWS;
#endif
    }

    float3 T = tangentWS.xyz;
    float tLen2 = dot(T, T);
    bool usedTangentFrame = false;
    if (tLen2 > 1e-8f)
    {
        T *= rsqrt(tLen2);
        T = T - dot(T, baseNormalWS) * baseNormalWS;
        const float tOrthoLen2 = dot(T, T);
        if (tOrthoLen2 > 1e-8f)
        {
            T *= rsqrt(tOrthoLen2);
            const float handedness = (abs(tangentWS.w) > 0.5f) ? tangentWS.w : 1.0f;
            const float3 B = SafeNormalize(cross(baseNormalWS, T)) * handedness;
            float3 shadedN = SafeNormalize(mapN.x * T + mapN.y * B + mapN.z * baseNormalWS);
            const float NoNg = dot(shadedN, baseNormalWS);
            if (NoNg < 0.0f)
                shadedN = SafeNormalize(shadedN - 2.0f * NoNg * baseNormalWS);
            result = shadedN;
            usedTangentFrame = true;
        }
    }

    if (!usedTangentFrame)
    {
        const float3 dp1 = ddx(positionWS);
        const float3 dp2 = ddy(positionWS);
        const float2 duv1 = ddx(uv);
        const float2 duv2 = ddy(uv);
        const float3 dp2perp = cross(dp2, baseNormalWS);
        const float3 dp1perp = cross(baseNormalWS, dp1);
        // Remove the screen-derivative orientation (as in the PBR shaders): otherwise
        // both axes can point backwards and turn bumps into cavities.
        const float frameOrientation = dot(cross(dp1, dp2), baseNormalWS) < 0.0f ? -1.0f : 1.0f;
        const float3 Traw = (dp2perp * duv1.x + dp1perp * duv2.x) * frameOrientation;
        const float3 Braw = (dp2perp * duv1.y + dp1perp * duv2.y) * frameOrientation;
        const float tRawLen2 = dot(Traw, Traw);
        const float refLen2 = max(dot(dp1, dp1), dot(dp2, dp2)) * max(dot(duv1, duv1), dot(duv2, duv2));
        if (tRawLen2 > refLen2 * 1e-6f && refLen2 > 0.0f)
        {
            T = Traw * rsqrt(tRawLen2);
            T = SafeNormalize(T - dot(T, baseNormalWS) * baseNormalWS);
            const float handedness = (dot(cross(baseNormalWS, T), Braw) >= 0.0f) ? 1.0f : -1.0f;
            const float3 B = cross(baseNormalWS, T) * handedness;
            float3 shadedN = SafeNormalize(mapN.x * T + mapN.y * B + mapN.z * baseNormalWS);
            const float NoNg = dot(shadedN, baseNormalWS);
            if (NoNg < 0.0f)
                shadedN = SafeNormalize(shadedN - 2.0f * NoNg * baseNormalWS);
            result = shadedN;
        }
    }
#endif
    return result;
}

#include "light_attenuation.hlsl"
#include "area_ltc.hlsl"

float CalcAttenuation(float dist, float range)
{
    return KromDistanceAttenuation(dist, range);
}

float CalcSpotAttenuation(float3 L, float3 spotDir, float cosInner, float cosOuter)
{
    return KromSpotAttenuation(L, spotDir, cosInner, cosOuter);
}

#include "shadow_csm_lookup.hlsl"
#include "pbr_gi.hlsl"

float CompareShadowManual(float2 uv, float cmpDepth)
{
    float sampledDepth = shadowMap.SampleLevel(sPoint, uv, 0).r;
    return (cmpDepth <= sampledDepth) ? 1.0f : 0.0f;
}

float CompareShadowManualBilinear(float2 uv, float cmpDepth, float4 atlasRect)
{
    float texelSize = max(shadowTexelSize, 1e-8f);
    float invTexelSize = 1.0f / texelSize;
    float halfTexel = texelSize * 0.5f;
    float2 minUv = atlasRect.xy + halfTexel.xx;
    float2 maxUv = atlasRect.xy + atlasRect.zw - halfTexel.xx;
    uv = clamp(uv, minUv, maxUv);

    float2 texelPos = uv * invTexelSize - 0.5f;
    float2 baseTexel = floor(texelPos);
    float2 fracTexel = frac(texelPos);

    float2 uv00 = (baseTexel + float2(0.5f, 0.5f)) * texelSize;
    float2 uv10 = uv00 + float2(texelSize, 0.0f);
    float2 uv01 = uv00 + float2(0.0f, texelSize);
    float2 uv11 = uv00 + float2(texelSize, texelSize);

    uv00 = clamp(uv00, minUv, maxUv);
    uv10 = clamp(uv10, minUv, maxUv);
    uv01 = clamp(uv01, minUv, maxUv);
    uv11 = clamp(uv11, minUv, maxUv);
    float c00 = CompareShadowManual(uv00, cmpDepth);
    float c10 = CompareShadowManual(uv10, cmpDepth);
    float c01 = CompareShadowManual(uv01, cmpDepth);
    float c11 = CompareShadowManual(uv11, cmpDepth);

    float cx0 = lerp(c00, c10, fracTexel.x);
    float cx1 = lerp(c01, c11, fracTexel.x);
    return lerp(cx0, cx1, fracTexel.y);
}

// Normal offset (world units) of normalBiasTexels shadow-map texels of this
// view at the receiver. The bias is set in texels like in Unity/Unreal, so one
// value fits every cascade: coarse cascades get a larger offset, fine ones a
// smaller one (a fixed world offset was too large near and too small far away).
float KromShadowNormalOffset(float3 positionWS, float4x4 shadowVP, float4 atlasRect, float normalBiasTexels)
{
    const float4 clip = mul(shadowVP, float4(positionWS, 1.0f));
    const float3 xRow = float3(shadowVP[0][0], shadowVP[0][1], shadowVP[0][2]);
    const float texelsPerWorld = 0.5f * length(xRow) * atlasRect.z /
                                 (max(shadowTexelSize, 1e-8f) * max(abs(clip.w), 1e-6f));
    return normalBiasTexels / max(texelsPerWorld, 1e-6f);
}

// Direction to the light being shaded; set before the shadow lookups.
static float3 gKromShadowToLight = float3(0.0f, 1.0f, 0.0f);

float4 ComputeShadowReceiverCS(float3 positionWS, float3 normalWS, float4x4 shadowVP, float normalBiasTexels,
                               float4 atlasRect)
{
    // As in Unity: less offset where the surface faces the light (1 - NdotL);
    // a floor under a low sun keeps most of it, a wall facing the sun none.
    const float facing = 1.0f - saturate(dot(normalWS, gKromShadowToLight));
    const float offset = KromShadowNormalOffset(positionWS, shadowVP, atlasRect, normalBiasTexels) * facing;
    return mul(shadowVP, float4(positionWS + normalWS * offset, 1.0f));
}

uint ChoosePointShadowFace(float3 lightToPoint)
{
    float3 axis = abs(lightToPoint);
    if (axis.x >= axis.y && axis.x >= axis.z)
        return lightToPoint.x >= 0.0f ? 0u : 1u;
    if (axis.y >= axis.z)
        return lightToPoint.y >= 0.0f ? 2u : 3u;
    return lightToPoint.z >= 0.0f ? 4u : 5u;
}

#include "shadow_receiver.hlsl"

float SampleShadowAtlas(float4 positionLightCS, float biasValue, float strengthValue, float4 atlasRect, float4x4 shadowVP)
{
    float result = 1.0f;

    if (shadowCascadeCount != 0u && strengthValue > 0.0f && positionLightCS.w > 1e-6f)
    {
        float3 posNDC = positionLightCS.xyz / positionLightCS.w;
        // DX11/Vulkan: render target V=0 oben, NDC Y=+1 = oben -> V=(1-y)/2.
        // Mit Y-Flip in shadowViewProj: posNDC.y = -clip_y, daher 0.5 - posNDC.y*0.5 = (1+clip_y)/2 = korrekte V.
        float2 localUv = float2(posNDC.x * 0.5f + 0.5f, 0.5f - posNDC.y * 0.5f);
        float depth = posNDC.z;

        const bool insideAtlas =
            localUv.x >= 0.0f && localUv.x <= 1.0f &&
            localUv.y >= 0.0f && localUv.y <= 1.0f &&
            depth > 0.0f;

        if (insideAtlas)
        {
            // A receiver beyond the far plane of the shadow view (further from the
            // light than its shadow distance) is compared just in front of that
            // plane: casters inside the shadow distance still shadow it, an empty
            // texel (cleared to 1) leaves it lit. Treated as lit outright, light
            // passed through every wall behind the shadow distance.
            depth = min(depth, 0.9999f);
            float2 uv = atlasRect.xy + localUv * atlasRect.zw;

            // Slope-scaled Receiver-Plane Depth Bias:
            // Verhindert Shadow Acne auf schrägen Flächen ohne übermäßiges Peter-Panning.

            float2 dDepth_dUV = KromShadowGradientFor(positionLightCS, shadowVP, atlasRect);
            float baseBias = KromShadowReceiverBias(biasValue, shadowVP);
            gKromShadowPlaneLimit = KromShadowPlaneLimit(shadowVP, atlasRect.z / max(shadowTexelSize, 1e-8f), depth);

            float visibility = 0.0f;

            [loop]
            for (int y = -1; y <= 1; ++y)
            {
                [loop]
                for (int x = -1; x <= 1; ++x)
                {
                    float2 offset = float2((float)x, (float)y) * shadowTexelSize;
                    float depthRef = depth + KromShadowPlaneTerm(dDepth_dUV, offset, shadowTexelSize) - baseBias;
                    visibility += CompareShadowManualBilinear(uv + offset, depthRef, atlasRect);
                }
            }

            visibility *= (1.0f / 9.0f);
            result = lerp(1.0f, visibility, saturate(strengthValue));
        }
    }

    return result;
}


#ifdef KROM_DEPTH_PREPASS
void main(PSInput IN)
#else
float4 main(PSInput IN) : SV_Target
#endif
{
#if !defined(KROM_DEPTH_PREPASS) && !defined(KROM_SHADOWS_NONE)
    gKromShadowDpdx = ddx(IN.positionWS);
    gKromShadowDpdy = ddy(IN.positionWS);
#endif
    float2 uv = IN.texCoord;
#ifdef KROM_MATERIAL_GRAPH
    EvaluateMaterialGraph(IN.texCoord, IN.positionWS);
    uv = KromGraphDirectUV(IN.texCoord);
#endif
#ifdef KROM_BASECOLOR_MAP
    float4 albedo4 = albedo.Sample(sLinear, uv) * baseColorFactor;
#else
    float4 albedo4 = baseColorFactor;
#endif

#ifdef KROM_MATERIAL_GRAPH
    float3 graphEmission;
    ApplyMaterialGraph(albedo4, graphEmission);
    const float2 normalUV = KromGraphNormalUV(uv);
#endif

    float opacity = albedo4.a * opacityFactor;
#ifdef KROM_ALPHA_TEST
    clip(opacity - alphaCutoff);
#endif
#ifndef KROM_DEPTH_PREPASS

    float3 geomN = SafeNormalize(IN.normalWS);
#ifndef KROM_MATERIAL_GRAPH
    const float2 normalUV = uv;
#endif
    float4 tangentWS = IN.tangentWS;
#ifdef KROM_MATERIAL_GRAPH
    if (KromGraphNormalUsesDerivedFrame())
        tangentWS = 0.0f;
#endif
    float3 N = SampleNormal(normalUV, geomN, tangentWS, IN.positionWS);
    float3 V = SafeNormalize(cameraPositionWS.xyz - IN.positionWS);
    float roughness = roughnessFactor;
#ifdef KROM_MATERIAL_GRAPH
    roughness = KromGraphRoughness(roughness);
#endif
    roughness = clamp(roughness, 0.04f, 1.0f);
    float shininess = lerp(128.0f, 8.0f, roughness);
    float specularStrength = saturate(metallicFactor);
#ifdef KROM_MATERIAL_GRAPH
    specularStrength = KromGraphMetallic(specularStrength);
#endif

    float3 lighting = albedo4.rgb * ambientColor.rgb * ambientColor.a;

    const uint2 contacts = KromLoadContacts(uint2(IN.positionCS.xy));
    float firstNoL = 0.0f;
    float firstShadowVisibility = 1.0f;

    [loop]
    for (uint i = 0; i < lightCount; ++i)
    {
        const float type = lights[i].params.w;
        KromRect rect = (KromRect)0;
        [branch] if (type > 2.5f)
        {
            rect = KromAreaRect(lights[i].positionWS.xyz - IN.positionWS, lights[i].directionWS, lights[i].params.xyz, lights[i].positionWS.w);
            if (rect.window <= 0.0f) continue;
        }
        float3 L = float3(0.0f, 1.0f, 0.0f);
        float attenuation = 1.0f;
        float shadowVisibility = 1.0f;

        if (type < 0.5f)
        {
            L = SafeNormalize(-lights[i].positionWS.xyz);
        }
        else
        {
            float3 toL = lights[i].positionWS.xyz - IN.positionWS;
            float dist = length(toL);
            L = (dist > 1e-5f) ? (toL / dist) : float3(0.0f, 1.0f, 0.0f);
            attenuation = CalcAttenuation(dist, lights[i].params.z);
            if (type > 1.5f && type < 2.5f)
                attenuation *= CalcSpotAttenuation(L, SafeNormalize(lights[i].directionWS.xyz),
                                                   lights[i].params.x, lights[i].params.y);
        }

#ifndef KROM_SHADOWS_NONE
        gKromShadowToLight = L;
        if (!(debugFlags & DBG_DISABLE_SHADOWS) && shadowLightCount > 0u)
        {
            [loop]
            for (uint shadowIndex = 0u; shadowIndex < shadowLightCount; ++shadowIndex)
            {
                if ((uint)(shadowLightMeta[shadowIndex].x + 0.5f) != i)
                    continue;
                const uint firstViewIndex = (uint)(shadowLightExtra[shadowIndex].x + 0.5f);
                const uint viewCount = (uint)(shadowLightExtra[shadowIndex].y + 0.5f);
                // The last atlas rectangle can extend well past the shadow
                // distance. Match PBR's transition in view depth, independent
                // of where that rectangle intersects the receiver.
                const float sunFade = type < 0.5f
                    ? KromShadowDistanceFade(IN.positionWS, shadowLightExtra[shadowIndex].z) : 0.0f;
                float farVisibility = 1.0f;
                if (sunFade > 0.0f && i + 1u == KromFarShadowLightPlusOne())
                    farVisibility = KromSampleFarShadow(IN.positionCS.xy);
                if (sunFade >= 1.0f)
                {
                    shadowVisibility = farVisibility;
                    break;
                }
                if (viewCount >= 6u)
                {
                    const uint faceIndex = ChoosePointShadowFace(IN.positionWS - lights[i].positionWS.xyz);
                    const uint viewIndex = firstViewIndex + faceIndex;
                    if (viewIndex < shadowViewCount && viewIndex < 16u)
                    {
                        shadowVisibility = SampleShadowAtlas(
                            ComputeShadowReceiverCS(IN.positionWS, geomN, shadowViewProjArray[viewIndex],
                                                    shadowLightMeta[shadowIndex].z, shadowViewRect[viewIndex]),
                            shadowLightMeta[shadowIndex].y,
                            shadowLightMeta[shadowIndex].w,
                            shadowViewRect[viewIndex], shadowViewProjArray[viewIndex]);
                    }
                }
                else if (type < 0.5f && viewCount > 1u)
                {
                    float cascadeBlend;
                    const uint cascadeIndex = ChooseCascadeIndexFromViewDepth(
                        IN.positionWS, viewCount, shadowLightExtra[shadowIndex].z, shadowLightExtra[shadowIndex].w, cascadeBlend);
                    [unroll]
                    for (uint attempt = 0u; attempt < 3u; ++attempt)
                    {
                        uint candidate = cascadeIndex;
                        if (attempt == 1u)
                        {
                            if (cascadeIndex == 0u) continue;
                            candidate = cascadeIndex - 1u;
                        }
                        else if (attempt == 2u)
                        {
                            candidate = cascadeIndex + 1u;
                            if (candidate >= viewCount) continue;
                        }

                        const uint viewIndex = firstViewIndex + candidate;
                        if (viewIndex < shadowViewCount && viewIndex < 16u)
                        {
                            float4 posLCS = ComputeShadowReceiverCS(IN.positionWS, geomN, shadowViewProjArray[viewIndex],
                                                                    shadowLightMeta[shadowIndex].z, shadowViewRect[viewIndex]);
                            float3 ndcPos = posLCS.xyz / posLCS.w;
                            if (abs(ndcPos.x) < 1.0f && abs(ndcPos.y) < 1.0f &&
                                ndcPos.z > 0.0f && ndcPos.z < 1.0f)
                            {
                                shadowVisibility = SampleShadowAtlas(posLCS,
                                    shadowLightMeta[shadowIndex].y,
                                    shadowLightMeta[shadowIndex].w,
                                    shadowViewRect[viewIndex], shadowViewProjArray[viewIndex]);
                                const uint nextView = viewIndex + 1u;
                                if (cascadeBlend > 0.0f && candidate == cascadeIndex && candidate + 1u < viewCount &&
                                    nextView < shadowViewCount && nextView < 16u)
                                {
                                    const float4 nextPos = ComputeShadowReceiverCS(IN.positionWS, geomN,
                                        shadowViewProjArray[nextView], shadowLightMeta[shadowIndex].z, shadowViewRect[nextView]);
                                    const float3 nextNdc = nextPos.xyz / nextPos.w;
                                    if (all(abs(nextNdc.xy) < 1.0f) && nextNdc.z > 0.0f && nextNdc.z < 1.0f)
                                    {
                                        const float nextVisibility = SampleShadowAtlas(nextPos, shadowLightMeta[shadowIndex].y,
                                            shadowLightMeta[shadowIndex].w, shadowViewRect[nextView], shadowViewProjArray[nextView]);
                                        shadowVisibility = lerp(shadowVisibility, nextVisibility, cascadeBlend);
                                    }
                                }
                                break;
                            }
                        }
                    }
                }
                else if (firstViewIndex < shadowViewCount && firstViewIndex < 16u)
                {
                    shadowVisibility = SampleShadowAtlas(
                        ComputeShadowReceiverCS(IN.positionWS, geomN, shadowViewProjArray[firstViewIndex],
                                                shadowLightMeta[shadowIndex].z, shadowViewRect[firstViewIndex]),
                        shadowLightMeta[shadowIndex].y,
                        shadowLightMeta[shadowIndex].w,
                        shadowViewRect[firstViewIndex], shadowViewProjArray[firstViewIndex]);
                }
                if (sunFade > 0.0f)
                    shadowVisibility = KromFadeSunShadow(shadowVisibility, farVisibility, sunFade);
                break;
            }
        }
        if (!(debugFlags & DBG_DISABLE_SHADOWS))
            shadowVisibility *= KromContactVisibility(contacts, i);
#endif
        [branch] if (type > 2.5f)
        {
            float3 radiance = lights[i].colorIntensity.rgb * lights[i].colorIntensity.w * shadowVisibility;
            float areaDiffuse = KromAreaDiffuse(rect, N);
            if (i == 0u) { firstNoL = areaDiffuse; firstShadowVisibility = shadowVisibility; }
            lighting += radiance * (albedo4.rgb * areaDiffuse +
                specularStrength * KromAreaSpecular(rect, N, V, roughness, 1.0f.xxx, 1.0f));
            continue;
        }
        attenuation *= shadowVisibility;

        float NoL = max(dot(N, L), 0.0f);
        if (i == 0u)
        {
            firstNoL = NoL;
            firstShadowVisibility = shadowVisibility;
        }
        float3 H = SafeNormalize(V + L);
        float spec = pow(max(dot(N, H), 0.0f), shininess) * specularStrength;
        float3 lightColor = lights[i].colorIntensity.rgb * lights[i].colorIntensity.w * attenuation;
        lighting += albedo4.rgb * lightColor * NoL;
        lighting += lightColor * spec;
    }

    float3 emissiveColor = emissiveFactor.rgb;
#ifdef KROM_EMISSIVE_MAP
    emissiveColor *= emissive.Sample(sLinear, uv).rgb;
#endif

#ifdef KROM_MATERIAL_GRAPH
    if (graphOutputs.y >= 0.0f)
        emissiveColor = graphEmission * emissiveFactor.rgb;
#endif

    if (debugFlags & DBG_VIEW_CONTACT_SHADOW) return float4(KromContactDebug(contacts).xxx, 1.0f);
    if (debugFlags & DBG_VIEW_NORMALS) return float4(N * 0.5f + 0.5f, 1.0f);
    if (debugFlags & DBG_VIEW_NOL)     return float4(firstNoL.xxx, 1.0f);
    if (debugFlags & DBG_VIEW_SHADOW)  return float4(firstShadowVisibility.xxx, 1.0f);

    return float4(lighting + emissiveColor, opacity);
#endif // KROM_DEPTH_PREPASS
}
