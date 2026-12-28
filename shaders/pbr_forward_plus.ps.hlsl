// =============================================================================
// KROM_PBR_INSTANCE_PARAMS
// KROM Engine - shaders/pbr_forward_plus.ps.hlsl
// Pixel Shader: PBR-Lit Forward+ (HLSL)
// =============================================================================

#include "krom_platform.hlsl"

struct GpuLightData
{
    float4 positionWS;
    float4 directionWS;
    float4 colorIntensity;
    float4 params;
};

struct GpuShadowLightData
{
    float4 meta;
    float4 extra;
    float4 params;   // x = ShadowFilter, y = lightSize, z = shadow mask channel or -1,
                     // w = TLAS node count of a ray-traced light (no views). Then x = rays per
                     // pixel where the light is traced while shading, and for the shadow mask
                     // pass extra.x = rays per pixel, extra.z = number of the light in its
                     // channel, extra.w = frame of the noise (addons/shadow/ShadowDenoise.hpp)
};

struct GpuShadowViewData
{
    float4 rect;
    float4x4 viewProj;
};

Texture2D                 albedo          : register(t0);
Texture2D                 normal          : register(t1);
Texture2D                 orm             : register(t2);
Texture2D                 emissive        : register(t3);
Texture2D                 shadowMap       : register(t4);
TextureCube               tIBLIrradiance  : register(t5);
TextureCube               tIBLPrefiltered : register(t6);
Texture2D                 tBRDFLut        : register(t7);
Texture2D                 gtaoAO          : register(t8); // Screen-space AO for this frame
Texture2D                 contactShadowTex : register(t20); // Per-light contact visibility (opaque pass)

KROM_BUFFER_SRV(StructuredBuffer<GpuLightData>, forwardPlusLights, 10);
KROM_BUFFER_SRV(StructuredBuffer<uint4>, forwardPlusTileHeaders, 11);
KROM_BUFFER_SRV(StructuredBuffer<uint>, forwardPlusLightIndices, 12);
KROM_BUFFER_SRV(StructuredBuffer<GpuShadowLightData>, shadowLights, 14);
KROM_BUFFER_SRV(StructuredBuffer<GpuShadowViewData>, shadowViews, 15);
#ifdef KROM_SHADOW_RAY
// Ray-traced point/spot shadows (ShadowMethod::Ray): the scene BVH at
// t24..t27 (BufSRVSlots::SceneBvhTlasNodes), above the material textures.
#define KROM_SCENE_BVH_HIGH_SLOTS 1
#include "scene_bvh_trace.hlsl"
#endif

SamplerState             sLinear       : register(s0);
SamplerState             sClamp        : register(s1);
SamplerState             sPoint        : register(s2);
SamplerComparisonState   shadowSampler : register(s3);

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
    uint         shadowBufferLightCount;
    uint         shadowBufferViewCount;
    float4       featureParams[24]; // add-on parameter blocks (FrameConstants::featureParams)
};

// GTAO add-on block (krom-gtao, featureParams slot 0, see kGtaoFrameParameterBlock):
// x = radius, y = bias, z = intensity, w = flags (uint bits)
#define gtaoRadius    (featureParams[0].x)
#define gtaoBias      (featureParams[0].y)
#define gtaoIntensity (featureParams[0].z)
#define gtaoEnabled   (asuint(featureParams[0].w))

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
    int    occlusionChannel;
    int    roughnessChannel;
    int    metallicChannel;
    float  occlusionBias;
    float  roughnessBias;
    float  metallicBias;
    float2 uvScale;
    float2 uvOffset;
    float  boxTileSize;
    float  clearcoatFactor;     // 0 = no clear coat layer (pbr_clearcoat.hlsl)
    float  clearcoatRoughness;
    float  specularFactor;      // byte 116; 0.5 = dielectric F0 0.04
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
    float4 tangentWS       : TEXCOORD3;
    float2 texCoord        : TEXCOORD0;
    float3 scaledLocalPosition : TEXCOORD4;
    float2 meshUV : TEXCOORD5;
    // Object origin in world space, constant per draw (meshlet debug colour).
    nointerpolation float3 objectOriginWS : TEXCOORD6;
#ifdef KROM_INSTANCED
    nointerpolation float3 instanceTint : TEXCOORD7;
#endif
};

static const float PI = 3.14159265358979323846f;
static const uint DBG_DISABLE_IBL_SPEC  = 1u << 0;
static const uint DBG_DISABLE_IBL       = 1u << 1;
static const uint DBG_DISABLE_SHADOWS   = 1u << 2;
static const uint DBG_DISABLE_AO        = 1u << 3;
static const uint DBG_DISABLE_NORMALMAP = 1u << 4;
static const uint DBG_VIEW_NORMALS      = 1u << 8;
static const uint DBG_VIEW_NOL          = 1u << 9;
static const uint DBG_VIEW_ROUGHNESS    = 1u << 10;
static const uint DBG_VIEW_METALLIC     = 1u << 11;
static const uint DBG_VIEW_AO           = 1u << 12;
static const uint DBG_VIEW_SHADOW       = 1u << 13;
static const uint DBG_VIEW_DIRECT_DIFF  = 1u << 14;
static const uint DBG_VIEW_DIRECT_SPEC  = 1u << 15;
static const uint DBG_VIEW_IBL_DIFF     = 1u << 16;
static const uint DBG_VIEW_IBL_SPEC     = 1u << 17;
static const uint DBG_VIEW_FRESNEL_F0   = 1u << 18;
static const uint DBG_VIEW_GTAO         = 1u << 20;
static const uint DBG_DISABLE_GTAO      = 1u << 21;
static const uint DBG_VIEW_CONTACT_SHADOW    = 1u << 22;
static const uint DBG_DISABLE_CONTACT_SHADOW = 1u << 23;
static const uint DBG_VIEW_SHADOW_CASCADE    = 1u << 24;
static const uint DBG_VIEW_MESHLETS          = 1u << 25;
// Must match kMeshletMaxTriangles: in the meshlet view every meshlet fills exactly
// this many triangles of the index buffer (GpuResourceRuntime pads with degenerates).
static const uint KROM_MESHLET_DEBUG_TRIANGLES = 124u;
static const uint FORWARD_PLUS_TILE_SIZE = 16u;

float3 SafeNormalize(float3 v)
{
    float len2 = dot(v, v);
    return (len2 > 1e-12f) ? (v * rsqrt(len2)) : float3(0.0f, 0.0f, 1.0f);
}

#include "pbr_shading_options.hlsl"

float G_SchlickGGX(float NoV, float roughness)
{
    float r = roughness + 1.0f;
    float k = (r * r) / 8.0f;
    return NoV / max(NoV * (1.0f - k) + k, 1e-6f);
}

float G_Smith(float NoV, float NoL, float roughness)
{
    return G_SchlickGGX(NoV, roughness) * G_SchlickGGX(NoL, roughness);
}

#include "pbr_specular.hlsl"

float SampleChannel(float4 v, int ch)
{
    float4 mask = float4(ch == 0 ? 1.0f : 0.0f,
                         ch == 1 ? 1.0f : 0.0f,
                         ch == 2 ? 1.0f : 0.0f,
                         ch == 3 ? 1.0f : 0.0f);
    return dot(v, mask);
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
        mapN = SafeNormalize(KromDecodeNormal(normal.Sample(sLinear, uv)));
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
        float3 dp1 = ddx(positionWS);
        float3 dp2 = ddy(positionWS);
        float2 duv1 = ddx(uv);
        float2 duv2 = ddy(uv);

        float3 dp2perp = cross(dp2, baseNormalWS);
        float3 dp1perp = cross(baseNormalWS, dp1);

        float3 T_raw = dp2perp * duv1.x + dp1perp * duv2.x;
        float3 B_raw = dp2perp * duv1.y + dp1perp * duv2.y;

        // Remove the screen-derivative orientation before constructing the UV frame.
        // Otherwise both axes can point backwards and turn bumps into cavities.
        const float frameOrientation = dot(cross(dp1, dp2), baseNormalWS) < 0.0f ? -1.0f : 1.0f;
        T_raw *= frameOrientation;
        B_raw *= frameOrientation;

        const float derivTLen2 = dot(T_raw, T_raw);
        const float dpLen2 = max(dot(dp1, dp1), dot(dp2, dp2));
        const float uvLen2 = max(dot(duv1, duv1), dot(duv2, duv2));
        const float relRef = dpLen2 * uvLen2;

        if (derivTLen2 > relRef * 1e-6f && relRef > 0.0f)
        {
            T = T_raw * rsqrt(derivTLen2);
            float3 T_gs = T - dot(T, baseNormalWS) * baseNormalWS;
            float tgs2 = dot(T_gs, T_gs);
            T = (tgs2 > 1e-6f) ? (T_gs * rsqrt(tgs2)) : T;

            float3 B_cross = cross(baseNormalWS, T);
            float handedness = (dot(B_cross, B_raw) >= 0.0f) ? 1.0f : -1.0f;
            float3 B = B_cross * handedness;

            float3 shadedN = SafeNormalize(mapN.x * T + mapN.y * B + mapN.z * baseNormalWS);
            float NoNg = dot(shadedN, baseNormalWS);
            if (NoNg < 0.0f)
                shadedN = SafeNormalize(shadedN - 2.0f * NoNg * baseNormalWS);
            result = shadedN;
        }
    }
#endif
    return result;
}


// Geometric specular antialiasing (Tokuyoshi & Kaplanyan 2019/2021, after
// Kaplanyan et al. 2016). The screen-space change of the shading normal is
// treated as a normal distribution inside the pixel footprint and added to the
// GGX alpha^2, so highlights narrower than a pixel stop flickering on
// normal-mapped surfaces and on curved glossy geometry. Per pixel, so it acts
// the same with and without MSAA. roughness is perceptual (alpha = r^2).
// Shading option bit 3; off = roughness unchanged.
static const float kSpecularAAVariance = 0.15915494f; // screen-space filter variance (1 / 2 pi)
static const float kSpecularAAMaxAlpha2 = 0.18f;      // upper bound of the added alpha^2

float ApplySpecularAADerivatives(float3 dndx, float3 dndy, float roughness)
{
    float kernelAlpha2 = min(2.0f * kSpecularAAVariance * (dot(dndx, dndx) + dot(dndy, dndy)),
                             kSpecularAAMaxAlpha2);
    // Degenerate derivatives (NaN) keep the material roughness.
    if (!shadingSpecularAA || !(kernelAlpha2 >= 0.0f))
        return roughness;
    float alpha = roughness * roughness;
    float aaRoughness = sqrt(sqrt(saturate(alpha * alpha + kernelAlpha2)));
    if (!(aaRoughness >= 0.0f))
        return roughness;
    return clamp(aaRoughness, roughness, 1.0f);
}

// For the lights: a highlight may be narrower than a pixel on curved geometry too.
float ApplySpecularAA(float3 shadingNormalWS, float roughness)
{
    return ApplySpecularAADerivatives(ddx(shadingNormalWS), ddy(shadingNormalWS), roughness);
}

// For the environment reflection: only the relief of the normal map counts. The
// curvature of the mesh is smooth from pixel to pixel; filtering it as well laid a
// dull rim around every round object.
float ApplySpecularAARelief(float3 shadingNormalWS, float3 geometryNormalWS, float roughness)
{
    const float3 relief = shadingNormalWS - geometryNormalWS;
    return ApplySpecularAADerivatives(ddx(relief), ddy(relief), roughness);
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

// Cascade choice and distance fade (shared with compute passes).
#include "shadow_csm_lookup.hlsl"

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
static float gMaskSunOffset = 0.0f;

float4 ComputeShadowReceiverCS(float3 positionWS, float3 normalWS, float4x4 shadowVP, float normalBiasTexels,
                               float4 atlasRect)
{
    const float facing = max(gMaskSunOffset, 1.0f - saturate(dot(normalWS, gKromShadowToLight)));
    const float offset = KromShadowNormalOffset(positionWS, shadowVP, atlasRect, normalBiasTexels) * facing;
    return mul(shadowVP, float4(positionWS + normalWS * offset, 1.0f));
}

uint ChoosePointShadowFace(float3 lightToPoint)
{
    const float3 axis = abs(lightToPoint);
    if (axis.x >= axis.y && axis.x >= axis.z)
        return lightToPoint.x >= 0.0f ? 0u : 1u;
    if (axis.y >= axis.z)
        return lightToPoint.y >= 0.0f ? 2u : 3u;
    return lightToPoint.z >= 0.0f ? 4u : 5u;
}

#include "pbr_shadow_poisson.hlsl"

float SampleShadowAtlas(float4 positionLightCS, float biasValue, float strengthValue, float4 atlasRect, float4x4 shadowVP)
{
    float result = 1.0f;

    if (shadowCascadeCount != 0u && strengthValue > 0.0f && positionLightCS.w > 1e-6f)
    {
        float3 posNDC = positionLightCS.xyz / positionLightCS.w;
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
            float2 atlasUv = atlasRect.xy + localUv * atlasRect.zw;

            // Only project the derivatives for a view that will actually be filtered.
            const float2 dDepth_dUV = KromShadowGradientFor(positionLightCS, shadowVP, atlasRect);
            // Nur ein winziger Epsilon-Floor gegen reines Z-Fighting — der konstante
            // Bias wird vom Slider gesteuert. Acne faengt der slope-scaled Term
            // (dDepth_dUV) adaptiv ab; ein grosser Floor wuerde Peter-Panning erzwingen.
            float baseBias = KromShadowReceiverBias(biasValue, shadowVP);
            gKromShadowPlaneLimit = KromShadowPlaneLimit(shadowVP, atlasRect.z / max(shadowTexelSize, 1e-8f), depth);
            float visibility = 0.0f;

            // PCSS only in its variant (ShaderVariantFlag::ShadowPcss): its code
            // path alone raises the register count of the whole shader, so
            // views without a PCSS light use the variant without it. A PCSS
            // light reaching the other one (its variant still compiling)
            // filters as Poisson meanwhile.
#ifdef KROM_SHADOW_PCSS
            if (gKromShadowFilter == 4u)
            {
                visibility = SampleShadowPcss(atlasUv, depth, dDepth_dUV, baseBias, atlasRect, shadowVP);
            }
            else
#endif
            if (gKromShadowFilter == 3u || gKromShadowFilter == 4u)
            {
                visibility = SampleShadowPoisson(atlasUv, depth, dDepth_dUV, baseBias, atlasRect);
            }
            else if (gKromShadowFilter >= 1u)
            {
                // Tent3x3 = 1, Tent5x5 = 2, Tent7x7 = 5 (ShadowFilter).
                const uint tentQuality = gKromShadowFilter == 5u ? 3u : min(gKromShadowFilter, 2u);
                visibility = SampleShadowTent(atlasUv, depth, dDepth_dUV, baseBias, atlasRect, tentQuality);
            }
            else
            {
                float depthRef = depth - baseBias;
                visibility = CompareShadowManualBilinear(atlasUv, depthRef, atlasRect);
            }

            result = lerp(1.0f, visibility, saturate(strengthValue));
        }
    }

    return result;
}

#include "pbr_clearcoat.hlsl"

// F0/F90 come from the caller, computed once per pixel instead of per light.
float3 EvalSpecularGGX(float3 N, float3 V, float3 L, float3 F0, float F90, float roughness)
{
    const float3 Hraw = V + L;
    const float hLen2 = dot(Hraw, Hraw);
    if (!(hLen2 > 1e-10f))
        return 0.0f.xxx;
    float3 H = Hraw * rsqrt(hLen2);
    float NoV = max(dot(N, V), 1e-4f);
    float NoL = max(dot(N, L), 0.0f);
    float NoH = max(dot(N, H), 0.0f);
    float HoV = saturate(dot(H, V));
    float3 F = F_Schlick(HoV, F0, F90);
    float D = D_GGX(N, H, NoH, roughness);
    if (shadingHeightCorrelatedVisibility)
        return max(D * V_SmithGGXCorrelated(NoV, NoL, roughness) * F * NoL, 0.0f.xxx);
    float G = G_Smith(NoV, NoL, roughness);
    return (D * G * F) / max(4.0f * NoV * NoL, 1e-4f) * NoL;
}

float3 SamplePrefilteredIBL(float3 R, float roughness, float reflectionMipBias)
{
    float lod = roughness * max(iblPrefilterLevels - 1.0f, 0.0f) + reflectionMipBias;
    return tIBLPrefiltered.SampleLevel(sClamp, SafeNormalize(R), lod).rgb;
}

uint2 ComputeTileCoord(float2 pixelPos)
{
    uint tileCountX = max(1u, (uint(screenSize.x) + FORWARD_PLUS_TILE_SIZE - 1u) / FORWARD_PLUS_TILE_SIZE);
    uint tileCountY = max(1u, (uint(screenSize.y) + FORWARD_PLUS_TILE_SIZE - 1u) / FORWARD_PLUS_TILE_SIZE);
    uint tileX = min(tileCountX - 1u, uint(pixelPos.x) / FORWARD_PLUS_TILE_SIZE);
    uint tileY = min(tileCountY - 1u, uint(pixelPos.y) / FORWARD_PLUS_TILE_SIZE);
    return uint2(tileX, tileY);
}

#include "pbr_box_projection.hlsl"

#include "pbr_local_probe.hlsl"
#include "pbr_gi.hlsl"

#include "pbr_ssr_output.hlsl"
#ifdef KROM_SHADOW_MASK_PASS
// The shadow mask pass (KromShadowMaskMain below) is this file's entry point.
#undef KROM_PBR_ENTRY
#define KROM_PBR_ENTRY KromShadePixelUnused
#endif

// GTAO multi-bounce fit (Jimenez et al. 2016): visibility and albedo to the
// occlusion including interreflections. Equals the input for black albedo and 1 at 1.
float3 GtaoMultiBounce(float visibility, float3 albedo)
{
    const float3 a =  2.0404f * albedo - 0.3324f;
    const float3 b = -4.7951f * albedo + 0.6417f;
    const float3 c =  2.7552f * albedo + 0.6903f;
    const float  x = visibility;
    return max(x.xxx, ((x * a + b) * x + c) * x);
}

// KROM_SSR_OUTPUT: also writes the SSR inputs (pbr_ssr_output.hlsl).

static const uint KROM_NO_SHADOW_ENTRY = 0xFFFFFFFFu;

// Entry of a light in shadowLights, KROM_NO_SHADOW_ENTRY for a light without shadow.
uint KromFindShadowEntry(uint lightIndex)
{
    [loop]
    for (uint shadowIndex = 0u; shadowIndex < shadowBufferLightCount; ++shadowIndex)
        if ((uint)(shadowLights[shadowIndex].meta.x + 0.5f) == lightIndex)
            return shadowIndex;
    return KROM_NO_SHADOW_ENTRY;
}

#ifdef KROM_SHADOW_RAY
// Width of the penumbra of the ray-traced light evaluated last (world units),
// 0 without a hit; for the denoiser of the shadow mask.
static float gKromShadowRayPenumbra = 0.0f;
#endif

// Shadow of one light at a surface point: picks the shadow view (cube face,
// cascade with transition band, spot) and filters it. 1 without a shadow.
// The opaque pass calls it inline; with KROM_SHADOW_MASK it reads the result
// of the shadow mask pass instead, which calls it per pixel
// (KromShadowMaskMain), so both paths share one implementation.
// shadowIndex: the light's entry in shadowLights (KromFindShadowEntry).
float KromEvaluateLightShadow(uint shadowIndex, GpuLightData light, float type, float3 positionWS,
                              float3 geomN, float3 L, out uint dbgCascade, out float4 dbgPosLCS,
                              out uint dbgViewIndex)
{
    float visibility = 1.0f;
    dbgCascade = 0xFFFFFFFFu;
    dbgPosLCS = float4(0.0f, 0.0f, 0.0f, 1.0f);
    dbgViewIndex = 0u;
    // Each branch below only picks the shadow view; the filter runs once
    // afterwards. fxc inlines every call, so one call site per filter keeps
    // the DX11 compile time down (three call sites took ~7 s).
    bool shadowSelected = false;
    uint shadowViewIndexSel = 0u;
    float4 shadowPosLCS = float4(0.0f, 0.0f, 0.0f, 1.0f);
    float shadowBiasSel = 0.0f;
    float shadowStrengthSel = 0.0f;
    uint shadowCascadeSel = 0xFFFFFFFFu;
    float shadowNormalBiasSel = 0.0f;
    // Cascade transition: the next cascade, mixed in with this weight. Its
    // receiver position is computed again when it is sampled (keeping it
    // here held four more registers across the whole selection).
    uint shadowViewIndexBlend = 0u;
    float shadowBlendWeight = 0.0f;
#ifdef KROM_SHADOW_RAY
    uint rayTlasNodeCount = 0u;
    float rayStrength = 0.0f;
#endif
    const GpuShadowLightData shadowLight = shadowLights[shadowIndex];
    const float4 shadowMeta = shadowLight.meta;
    const float4 shadowExtra = shadowLight.extra;
    const uint firstViewIndex = (uint)(shadowExtra.x + 0.5f);
    const uint viewCount = (uint)(shadowExtra.y + 0.5f);
#ifdef KROM_SHADOW_RAY
    if (viewCount == 0u)
    {
        // No shadow map: a ray-traced light (params.w = TLAS node count),
        // traced below. Without KROM_SHADOW_RAY (its variant still compiling)
        // it stays unshadowed.
        rayTlasNodeCount = (uint)(shadowLight.params.w + 0.5f);
        rayStrength = saturate(shadowMeta.w);
    }
    else
#endif
    if (viewCount > 0u)
    {
        if (viewCount >= 6u)
        {
            const uint faceIndex = ChoosePointShadowFace(positionWS - light.positionWS.xyz);
            const uint viewIndex = firstViewIndex + faceIndex;
            if (viewIndex < shadowBufferViewCount)
            {
                shadowSelected = true;
                shadowViewIndexSel = viewIndex;
                shadowPosLCS = ComputeShadowReceiverCS(positionWS, geomN, shadowViews[viewIndex].viewProj,
                                                       shadowMeta.z, shadowViews[viewIndex].rect);
            }
        }
        else if (type < 0.5f && viewCount > 1u)
        {
            // Directional CSM: try the depth-selected cascade, then its tighter
            // and wider neighbours, and filter only the first one that contains
            // the receiver. The filter runs once after the selection loop so fxc
            // does not inline the whole shadow filter per attempt.
            float cascadeBlend = 0.0f;
            uint cascadeIndex = ChooseCascadeIndexFromViewDepth(
                positionWS, viewCount, shadowExtra.z, shadowExtra.w, cascadeBlend);
            uint selectedViewIndex = 0xFFFFFFFFu;
            float4 selectedPosLCS = float4(0.0f, 0.0f, 0.0f, 1.0f);
            // [loop]: one shadow view matrix at a time (unrolled, all three
            // were loaded and held at once).
            [loop]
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
                if (viewIndex < shadowBufferViewCount)
                {
                    const GpuShadowViewData shadowView = shadowViews[viewIndex];
                    const float4 posLCS = ComputeShadowReceiverCS(
                        positionWS, geomN,
                        shadowView.viewProj,
                        shadowMeta.z,
                        shadowView.rect);
                    const float3 ndcPos = posLCS.xyz / posLCS.w;
                    if (abs(ndcPos.x) < 1.0f && abs(ndcPos.y) < 1.0f &&
                        ndcPos.z >= 0.0f && ndcPos.z < 1.0f)
                    {
                        selectedViewIndex = viewIndex;
                        selectedPosLCS = posLCS;
                        break;
                    }
                }
            }

            if (selectedViewIndex != 0xFFFFFFFFu)
            {
                shadowSelected = true;
                shadowViewIndexSel = selectedViewIndex;
                shadowCascadeSel = selectedViewIndex - firstViewIndex;
                // In the last part of a cascade the next one is mixed in
                // (both filtered), so sharpness changes smoothly.
                const uint blendView = selectedViewIndex + 1u;
                if (cascadeBlend > 0.0f && shadowCascadeSel == cascadeIndex &&
                    cascadeIndex + 1u < viewCount && blendView < shadowBufferViewCount)
                {
                    const float4 blendPos = ComputeShadowReceiverCS(positionWS, geomN,
                        shadowViews[blendView].viewProj, shadowMeta.z, shadowViews[blendView].rect);
                    const float3 blendNdc = blendPos.xyz / blendPos.w;
                    if (abs(blendNdc.x) < 1.0f && abs(blendNdc.y) < 1.0f &&
                        blendNdc.z > 0.0f && blendNdc.z < 1.0f)
                    {
                        shadowViewIndexBlend = blendView;
                        shadowBlendWeight = cascadeBlend;
                    }
                }
                shadowPosLCS = selectedPosLCS;
            }
        }
        else if (firstViewIndex < shadowBufferViewCount)
        {
            // Spot or single-cascade directional
            shadowSelected = true;
            shadowViewIndexSel = firstViewIndex;
            if (type < 0.5f)
                shadowCascadeSel = 0u;
            shadowPosLCS = ComputeShadowReceiverCS(positionWS, geomN,
                                                   shadowViews[firstViewIndex].viewProj, shadowMeta.z,
                                                   shadowViews[firstViewIndex].rect);
        }
        shadowBiasSel = shadowMeta.y;
        shadowNormalBiasSel = shadowMeta.z;
        // Without the fade at the shadow distance: the opaque pass applies it
        // (KromFadeSunShadow), the mask is too coarse for it.
        shadowStrengthSel = type < 0.5f ? KromCascadeStrength(positionWS, shadowExtra.z, shadowMeta.w) : shadowMeta.w;
        KromSelectShadowFilter(shadowLight.params);
    }

#ifdef KROM_SHADOW_RAY
    if (rayTlasNodeCount > 0u && rayStrength > 0.0f)
    {
        // Any-hit rays through the scene BVH to random points of the light, a
        // disk facing the surface (lightSize = its diameter, 0 = hard shadow).
        // Only the mask pass may take a single ray with new noise each frame:
        // its denoiser averages the pixels around and the frames before. A
        // pass that shades directly has none (transparent surfaces, no mask in
        // this view), so it takes several with noise that stands still.
#ifdef KROM_SHADOW_MASK_PASS
        const float raysWanted = shadowExtra.x;
        const float noiseFrame = shadowExtra.w;
#else
        const float raysWanted = shadowLight.params.x;
        const float noiseFrame = 0.0f;
#endif
        const float3 toLight = light.positionWS.xyz - positionWS;
        const float lightDistance = length(toLight);
        if (lightDistance > 1e-3f)
        {
            // Off the surface, towards the light's side (two-sided surfaces);
            // the depth of distant pixels is coarse, so the offset grows. Never
            // more than a quarter of the way to the light (a light close to
            // the surface would otherwise end up behind the origin).
            // A panel may straddle the tangent plane. Its centre crossing the
            // horizon must not flip the origin through the receiver.
            const float3 n = type < 2.5f && dot(geomN, toLight) < 0.0f ? -geomN : geomN;
            const float offset = min(0.01f + 0.001f * length(cameraPositionWS.xyz - positionWS),
                                     0.25f * lightDistance);
            const float3 origin = positionWS + n * offset;
            // Direction and length from the moved origin, so the ray still
            // ends at the light.
            KromRect emitter = (KromRect)0;
            if (type > 2.5f)
                emitter = KromAreaRect(toLight, light.directionWS, light.params.xyz, light.positionWS.w);
            const float3 originToCentre = type > 2.5f ? emitter.c - n * offset : light.positionWS.xyz - origin;
            const float centreDistance = length(originToCentre);
            const float lightRadius = 0.5f * max(shadowLight.params.y, 0.0f);
            // params.y is the effective long edge for the denoiser. Recover
            // the artist's fraction from the unclipped panel, even with doors.
            float panelSampleScale = 1.0f;
            if (type > 2.5f)
            {
                float halfEdge = max(length(light.directionWS.xyz), length(float3(light.params.xy, light.directionWS.w)));
                panelSampleScale = saturate(lightRadius / max(halfEdge, 1e-6f));
            }
            const float3 axis = originToCentre / max(centreDistance, 1e-4f);
            const float3 side = normalize(cross(abs(axis.y) < 0.9f ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f), axis));
            const float3 upward = cross(axis, side);
            // Two noise values per pixel that differ from frame to frame (R2 sequence).
            const float2 rayNoise = frac(float2(KromInterleavedGradientNoise(gKromShadowPixelPos),
                                                KromInterleavedGradientNoise(gKromShadowPixelPos.yx + 61.0f)) +
                                         noiseFrame * float2(0.75487766f, 0.56984029f));
            const uint rayCount = clamp((uint)(raysWanted + 0.5f), 1u, 8u);
            // A light larger than the near limit below is a ball of that size:
            // its own lamp mesh must not shadow.
            const float lightMargin = type > 2.5f ? 0.005f : max(0.1f, lightRadius);
            float blocked = 0.0f;
            float penumbra = 0.0f;
            // The penumbra widens with the distance of the occluder: the one
            // ray of the mask needs the nearest, the others any.
#ifdef KROM_SHADOW_MASK_PASS
            const bool nearest = rayCount == 1u && lightRadius > 0.0f;
#else
            const bool nearest = false;
#endif
            // Stop short of the light, which often sits inside its lamp mesh
            // (the shadow maps clip it with their 0.1 near plane). Both faces
            // count, as in the shadow maps (the shadow pass draws both).
            TraceStats rayStats = TraceStatsZero();
            [loop]
            for (uint rayIndex = 0u; rayIndex < rayCount; ++rayIndex)
            {
                float s, c;
                sincos(float(rayIndex) * 2.39996323f + rayNoise.x * 6.28318531f, s, c);
                const float r = sqrt((float(rayIndex) + rayNoise.y) / float(rayCount)) * lightRadius;
                float3 originToLight = originToCentre + (side * c + upward * s) * r;
                if (type > 2.5f)
                {
                    // Stratify on the actual rotated rectangle, not a camera-facing disk.
                    float2 uv = frac(rayNoise + float(rayIndex) * float2(0.75487766f, 0.56984029f)) * 2.0f - 1.0f;
                    // Contract around the visible part's midpoint. At zero
                    // every ray is identical, without changing LTC radiance.
                    uv *= panelSampleScale;
                    // Restrict the sample to the part above the receiver plane.
                    // Clip the first coordinate against the highest possible
                    // second coordinate, then clip the second for this slice.
                    float2 slope = float2(dot(n, emitter.x), dot(n, emitter.y));
                    float2 reach = abs(slope);
                    float height = dot(n, emitter.c);
                    if (height + reach.x + reach.y <= 0.0f) continue;
                    float lowX = clamp(-(height + reach.y) / max(reach.x, 1e-8f), -1.0f, 1.0f);
                    float u = lerp(lowX, 1.0f, 0.5f + 0.5f * uv.x);
                    float lowY = clamp(-(height + reach.x * u) / max(reach.y, 1e-8f), -1.0f, 1.0f);
                    float v = lerp(lowY, 1.0f, 0.5f + 0.5f * uv.y);
                    originToLight = originToCentre + emitter.x * (slope.x < 0.0f ? -u : u)
                                                  + emitter.y * (slope.y < 0.0f ? -v : v);
                }
                const float rayLength = length(originToLight);
                const float tMax = rayLength - min(lightMargin, 0.5f * rayLength);
                float hitDistance = 0.0f;
                // Not one condition: FXC evaluates both sides of &&, and a zero length is a NaN ray.
                bool hitCaster = false;
                [branch] if (rayLength > 1e-4f)
                    hitCaster = TraceShadowBothFaces(origin, originToLight / rayLength, 0.0f, tMax, rayTlasNodeCount,
                                                     nearest, hitDistance, rayStats);
                if (hitCaster)
                {
                    blocked += 1.0f;
                    penumbra += 2.0f * lightRadius * hitDistance / max(rayLength - hitDistance, 1e-3f);
                }
            }
            visibility = 1.0f - rayStrength * blocked / float(rayCount);
            gKromShadowRayPenumbra = penumbra / max(blocked, 1.0f);
        }
    }
#endif

    if (shadowSelected)
    {
        // One filter call site (fxc inlines it once); two passes only in
        // the cascade transition band. Each pass loads its own view and
        // computes its gradient, so only one view is held at a time.
        const uint shadowSampleCount = shadowBlendWeight > 0.0f ? 2u : 1u;
        float blendedVisibility = 0.0f;
        [loop]
        for (uint shadowSample = 0u; shadowSample < shadowSampleCount; ++shadowSample)
        {
            const GpuShadowViewData sampleView = shadowViews[shadowSample == 0u ? shadowViewIndexSel : shadowViewIndexBlend];
            const float4 samplePos = shadowSample == 0u ? shadowPosLCS
                : ComputeShadowReceiverCS(positionWS, geomN, sampleView.viewProj, shadowNormalBiasSel, sampleView.rect);
            const float sampleWeight = shadowSample == 0u ? 1.0f - shadowBlendWeight : shadowBlendWeight;
            KromPreparePcss(sampleView.viewProj, sampleView.rect, positionWS, L);
            blendedVisibility += sampleWeight *
                SampleShadowAtlas(samplePos, shadowBiasSel, shadowStrengthSel, sampleView.rect, sampleView.viewProj);
        }
        visibility = blendedVisibility;
        dbgCascade = shadowCascadeSel;
        dbgPosLCS = shadowPosLCS;
        dbgViewIndex = shadowViewIndexSel;
    }
    return visibility;
}

// Shadow mask (prototype, doc: Unreal's forward screen space shadow mask):
// the shadow mask pass writes the visibility of the shadow lights after the
// depth prepass, one channel per light. Lights that do not reach the same place
// share a channel (addons/shadow/ShadowMaskChannels.hpp, like Unreal's shadow
// map channels): params.z of a shadow light names it, -1 none. The
// KROM_SHADOW_MASK variant of the opaque pass reads it instead of filtering,
// which keeps the filter code and its registers out of this shader. With
// KROM_SHADOW_MASK_PARTIAL more lights overlap than there are channels: those
// without one are filtered or traced here like without the mask.
int KromShadowMaskChannel(GpuShadowLightData shadowLight)
{
    return (int)floor(shadowLight.params.z + 0.5f);
}
#ifdef KROM_SHADOW_MASK
Texture2D shadowMaskTex : register(t23);
#endif

#ifdef KROM_DEPTH_PREPASS
void main(PSInput IN)
#else
float4 KROM_PBR_ENTRY(PSInput IN, uint kromPrimitiveId : SV_PrimitiveID) : SV_Target
#endif
{
#ifndef KROM_DEPTH_PREPASS
    if (debugFlags & DBG_VIEW_MESHLETS)
    {
        // Meshlet number per draw, mixed with the object origin so that meshlet 0
        // of different objects does not share one colour.
        const uint3 o = asuint(IN.objectOriginWS);
        uint h = (kromPrimitiveId / KROM_MESHLET_DEBUG_TRIANGLES) * 2654435761u
               ^ (o.x * 73856093u) ^ (o.y * 19349663u) ^ (o.z * 83492791u);
        h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12;
        const float3 c = float3((h & 0xFFu), ((h >> 8) & 0xFFu), ((h >> 16) & 0xFFu)) / 255.0f;
        const float shade = 0.55f + 0.45f * saturate(dot(normalize(IN.normalWS), normalize(float3(0.3f, 0.8f, 0.5f))));
        return float4((0.25f + 0.75f * c) * shade, 1.0f);
    }
#endif
#ifndef KROM_SHADOWS_NONE
    gKromShadowPixelPos = IN.positionCS.xy;
    gKromShadowDpdx = ddx(IN.positionWS);
    gKromShadowDpdy = ddy(IN.positionWS);
#endif
    float2 uv = KromPbrUV(IN.texCoord, IN.scaledLocalPosition, boxTileSize);
#ifdef KROM_MATERIAL_GRAPH
    EvaluateMaterialGraph(boxTileSize > 0.0f ? uv : IN.meshUV, IN.positionWS);
    if (boxTileSize <= 0.0f)
        uv = KromGraphDirectUV(uv, IN.meshUV, uvScale, uvOffset);
#endif
    float4 tint = baseColorFactor;
#ifdef KROM_INSTANCED
    tint.rgb = IN.instanceTint;
#endif
#ifdef KROM_BASECOLOR_MAP
    float4 albedo4 = albedo.Sample(sLinear, uv) * tint;
#else
    float4 albedo4 = tint;
#endif
#ifdef KROM_MATERIAL_GRAPH
    float3 graphEmission;
    ApplyMaterialGraph(albedo4, graphEmission);
    // A UV node linked to the normal or ORM texture node moves those maps too.
    const float2 ormUV = KromGraphOrmUV(uv);
    const float2 normalUV = KromGraphNormalUV(uv);
#else
    const float2 ormUV = uv;
    const float2 normalUV = uv;
#endif
    float3 albedoValue = albedo4.rgb;
    float opacity = albedo4.a * opacityFactor;
#ifdef KROM_ALPHA_TEST
    clip(opacity - alphaCutoff);
#endif
#ifndef KROM_DEPTH_PREPASS

    float metallic = saturate(metallicFactor);
    float roughness = saturate(roughnessFactor);
    float specular = saturate(specularFactor);
    float ao = 1.0f;
#ifdef KROM_ORM_MAP
    float3 ormSample = orm.Sample(sLinear, ormUV).rgb;
    ao = lerp(1.0f, ormSample.r, saturate(occlusionStrength));
    roughness = saturate(ormSample.g * roughnessFactor);
    metallic = saturate(ormSample.b * metallicFactor);
#elif defined(KROM_CHANNEL_MAP)
    float4 maskSample = orm.Sample(sLinear, ormUV);
    ao = (occlusionChannel >= 0) ? saturate(SampleChannel(maskSample, occlusionChannel) * occlusionStrength + occlusionBias)
                                 : saturate(occlusionStrength);
    roughness = (roughnessChannel >= 0) ? saturate(SampleChannel(maskSample, roughnessChannel) * roughnessFactor + roughnessBias)
                                        : saturate(roughnessFactor);
    metallic = (metallicChannel >= 0) ? saturate(SampleChannel(maskSample, metallicChannel) * metallicFactor + metallicBias)
                                      : saturate(metallicFactor);
#endif
#ifdef KROM_MATERIAL_GRAPH
    metallic = KromGraphMetallic(metallic);
    roughness = KromGraphRoughness(roughness);
    specular = KromGraphSpecular(specular);
#endif
    roughness = clamp(roughness, 0.04f, 1.0f);
    if (debugFlags & DBG_DISABLE_AO)
        ao = 1.0f;

    float3 geomN = SafeNormalize(IN.normalWS);
    // A zero tangent selects the frame derived from the sampled UVs.
    bool deriveNormalFrame = boxTileSize > 0.0f;
#ifdef KROM_MATERIAL_GRAPH
    deriveNormalFrame = deriveNormalFrame || KromGraphNormalUsesDerivedFrame();
#endif
    float4 tangentWS = deriveNormalFrame ? 0.0f : IN.tangentWS;
    float3 N = (debugFlags & DBG_DISABLE_NORMALMAP) ? geomN : SampleNormal(normalUV, geomN, tangentWS, IN.positionWS);
    const float reflectionRoughness = ApplySpecularAARelief(N, geomN, roughness);
    roughness = ApplySpecularAA(N, roughness);

    float3 V = SafeNormalize(cameraPositionWS.xyz - IN.positionWS);
    float NoV = max(dot(N, V), 1e-4f);
    float3 F0 = KromSpecularF0(albedoValue, metallic, specular);
    float F90 = KromSpecularF90(metallic, specular);
    float3 F_a = F_SchlickRoughness(NoV, F0, roughness, F90);
    float3 kD_a = (1.0f.xxx - F_a) * (1.0f - metallic);

    // Clear coat layer (material): own roughness, geometric normal.
    const float coatStrength = saturate(clearcoatFactor);
    const float3 coatN = geomN;
    float coatRoughness = 0.04f;
    float coatFv = 0.0f;
    if (coatStrength > 0.0f)
    {
        coatRoughness = ApplySpecularAA(coatN, clamp(clearcoatRoughness, 0.04f, 1.0f));
        coatFv = KromClearcoatFresnel(max(dot(coatN, V), 1e-4f), coatStrength);
    }

    // Multi-scatter energy compensation (shading option) scales only the base
    // specular lobe. It is applied to the summed direct specular after the light
    // loop, so the BRDF LUT is read once there for it and the IBL specular.

    const uint2 contacts = KromLoadContacts(uint2(IN.positionCS.xy));
#ifndef KROM_SHADOWS_NONE
    // Far shadow of the sun beyond the cascades (pbr_gi.hlsl); 1 without one.
    const uint farShadowLightPlusOne = KromFarShadowLightPlusOne();
    float farShadowVisibility = 1.0f;
    if (farShadowLightPlusOne != 0u && !(debugFlags & DBG_DISABLE_SHADOWS))
        farShadowVisibility = KromSampleFarShadow(IN.positionCS.xy);
#endif

    float3 totalDirectDiffuse = float3(0.0f, 0.0f, 0.0f);
    float3 totalDirectSpecular = float3(0.0f, 0.0f, 0.0f);   // base lobe, without energy compensation
    float3 totalCoatSpecular = float3(0.0f, 0.0f, 0.0f);
    float firstNoL = 0.0f;
    float firstShadowVisibility = 1.0f;
    // DBG_VIEW_SHADOW_CASCADE: first directional shadow that was sampled.
    uint   dbgShadowCascade = 0xFFFFFFFFu;
    float4 dbgShadowPosLCS = float4(0.0f, 0.0f, 0.0f, 1.0f);
    uint   dbgShadowViewIndex = 0u;
    float  dbgShadowVisibility = 1.0f;

    uint tileCountX = max(1u, (uint(screenSize.x) + FORWARD_PLUS_TILE_SIZE - 1u) / FORWARD_PLUS_TILE_SIZE);
    uint2 tileCoord = ComputeTileCoord(IN.positionCS.xy);
    uint tileIndex = tileCoord.y * tileCountX + tileCoord.x;
    uint4 tileHeader = forwardPlusTileHeaders[tileIndex];
    // tileHeader.z = reserved0 = tatsächlich gespeicherte Einträge (Compute-Pfad setzt via InterlockedMax).
    // Nicht tileHeader.y (count) nutzen: der AtomicAdd-Zähler überläuft fpMaxLightsPerTile wenn mehr
    // Lichter das Tile beanspruchen als Platz ist. tileHeader.y begrenzt auch nicht korrekt auf
    // lightCount aus dem PerFrame-CB (max 7 Inline-Lichter ≠ Forward+-Puffer-Größe).
    uint storedLightCount = tileHeader.z;
#if defined(KROM_SHADOW_MASK) && !defined(KROM_SHADOWS_NONE)
    const float4 shadowMaskTexel = shadowMaskTex.Load(int3(int2(IN.positionCS.xy), 0));
#endif

    [loop]
    for (uint localLightIndex = 0u; localLightIndex < storedLightCount; ++localLightIndex)
    {
        uint lightIndex = forwardPlusLightIndices[tileHeader.x + localLightIndex];
        const GpuLightData light = forwardPlusLights[lightIndex];
        const float type = light.params.w;
        KromRect rect = (KromRect)0;
        [branch] if (type > 2.5f)
        {
            rect = KromAreaRect(light.positionWS.xyz - IN.positionWS, light.directionWS, light.params.xyz, light.positionWS.w);
            if (rect.window <= 0.0f) continue;
        }
        float3 L = float3(0.0f, 1.0f, 0.0f);
        float atten = 1.0f;
        float shadowVisibility = 1.0f;

        if (type < 0.5f)
        {
            L = SafeNormalize(-light.positionWS.xyz);
        }
        else
        {
            float3 toL = light.positionWS.xyz - IN.positionWS;
            float dist = length(toL);
            L = (dist > 1e-5f) ? (toL / dist) : float3(0.0f, 1.0f, 0.0f);
            atten = CalcAttenuation(dist, light.params.z);
            if (type > 1.5f && type < 2.5f)
                atten *= CalcSpotAttenuation(L, SafeNormalize(light.directionWS.xyz), light.params.x, light.params.y);
        }

        // Early out before shadows and BRDF: the light contributes nothing when it
        // does not reach the pixel (range/cone) or faces away from the shading normal
        // and, with clear coat, from the coat normal too (both lobes scale by their NoL).
        // Gradients are taken once before the loop, so the divergent branch is safe.
        const float NoL_i = max(dot(N, L), 0.0f);
        const bool coatFacesLight = coatStrength > 0.0f && dot(coatN, L) > 0.0f;
        if (type < 2.5f && (atten <= 0.0f || (NoL_i <= 0.0f && !coatFacesLight)))
        {
            if (localLightIndex == 0u)
                firstNoL = NoL_i;
            continue;
        }

#ifndef KROM_SHADOWS_NONE
        gKromShadowToLight = L;
        // Without an entry (seen from beyond its shadow distance) the sun has no
        // cascades, only the far shadow.
        float sunShadowFade = 1.0f;
        if (!(debugFlags & DBG_DISABLE_SHADOWS) && shadowBufferLightCount > 0u)
        {
            if (type < 0.5f)
            {
                // One sun: its shadow distance is in the frame block (0 = no
                // cascades), so no pixel has to search shadowLights for it.
                float sunShadowDistance = featureParams[6].w;
                [branch]
                if (sunShadowDistance < 0.0f)
                {
                    const uint sunEntry = KromFindShadowEntry(lightIndex);
                    sunShadowDistance = sunEntry != KROM_NO_SHADOW_ENTRY ? shadowLights[sunEntry].extra.z : 0.0f;
                }
                if (sunShadowDistance > 0.0f)
                    sunShadowFade = KromShadowDistanceFade(IN.positionWS, sunShadowDistance);
            }
#if defined(KROM_SHADOW_MASK) && !defined(KROM_SHADOW_MASK_PARTIAL)
            // Complete mask: the frame block already maps the first ten visible
            // lights to channels. Avoid walking shadowLights for every pixel.
            const uint channels = asuint(featureParams[6].z);
            [branch]
            if (lightIndex < 10u && channels != 0u)
            {
                const uint channelPlusOne = (channels >> (3u * lightIndex)) & 7u;
                if (channelPlusOne != 0u)
                    shadowVisibility = shadowMaskTexel[channelPlusOne - 1u];
            }
            else
#endif
            {
                const uint shadowEntry = KromFindShadowEntry(lightIndex);
                if (shadowEntry != KROM_NO_SHADOW_ENTRY)
                {
#ifdef KROM_SHADOW_MASK
                    const int maskChannel = KromShadowMaskChannel(shadowLights[shadowEntry]);
                    if (maskChannel >= 0 && maskChannel <= 3)
                        shadowVisibility = shadowMaskTexel[maskChannel];
#endif
#if defined(KROM_SHADOW_MASK) && defined(KROM_SHADOW_MASK_PARTIAL)
                    else
#endif
#if !defined(KROM_SHADOW_MASK) || defined(KROM_SHADOW_MASK_PARTIAL)
                    {
                        uint lightDbgCascade;
                        float4 lightDbgPosLCS;
                        uint lightDbgViewIndex;
                        shadowVisibility = KromEvaluateLightShadow(shadowEntry, light, type, IN.positionWS, geomN, L,
                                                                   lightDbgCascade, lightDbgPosLCS, lightDbgViewIndex);
                        if (dbgShadowCascade == 0xFFFFFFFFu && lightDbgCascade != 0xFFFFFFFFu)
                        {
                            dbgShadowCascade = lightDbgCascade;
                            dbgShadowPosLCS = lightDbgPosLCS;
                            dbgShadowViewIndex = lightDbgViewIndex;
                            dbgShadowVisibility = shadowVisibility;
                        }
                    }
#endif
                }
            }
        }
        // Over the last part of the shadow distance the cascades hand over to the
        // far shadow (or to no shadow without one) instead of ending in a hard line.
        if (type < 0.5f)
            shadowVisibility = KromFadeSunShadow(shadowVisibility,
                lightIndex + 1u == farShadowLightPlusOne ? farShadowVisibility : 1.0f, sunShadowFade);
        // Only this light receives its own contact visibility.
        if (!(debugFlags & DBG_DISABLE_SHADOWS))
            shadowVisibility *= KromContactVisibility(contacts, lightIndex);
#endif // !KROM_SHADOWS_NONE

        [branch] if (type > 2.5f)
        {
            float3 radiance = light.colorIntensity.rgb * light.colorIntensity.w * shadowVisibility;
            float areaDiffuse = KromAreaDiffuse(rect, N);
            if (localLightIndex == 0u) { firstNoL = areaDiffuse; firstShadowVisibility = shadowVisibility; }
            float3 base = radiance * (1.0f - coatFv);
            totalDirectDiffuse += base * kD_a * albedoValue * areaDiffuse;
            totalDirectSpecular += base * KromAreaSpecular(rect, N, V, roughness, F0, F90);
            if (coatStrength > 0.0f)
                totalCoatSpecular += radiance * coatStrength * KromAreaSpecular(rect, coatN, V, coatRoughness, 0.04f.xxx, 1.0f);
            continue;
        }
        atten *= shadowVisibility;
        float3 lightColor = light.colorIntensity.rgb * light.colorIntensity.w * atten;
        if (localLightIndex == 0u)
        {
            firstNoL = NoL_i;
            firstShadowVisibility = shadowVisibility;
        }

        // Diffuse weight: view-angle Fresnel for all lights, or per light from the half vector.
        // Burley (shading option) scales the Lambert term per light.
        float3 kD_i = kD_a;
        float  diffuseShape = 1.0f;
        if (shadingPerLightDiffuseFresnel || shadingBurleyDiffuse)
        {
            const float LoH_i = saturate(dot(SafeNormalize(V + L), L));
            if (shadingPerLightDiffuseFresnel)
                kD_i = (1.0f.xxx - F_Schlick(LoH_i, F0, F90)) * (1.0f - metallic);
            if (shadingBurleyDiffuse)
                diffuseShape = KromBurleyDiffuseFactor(NoV, NoL_i, LoH_i, roughness);
        }
        float3 lightDiffuse = (kD_i * albedoValue * (diffuseShape / PI)) * NoL_i * lightColor;
        float3 lightSpecular = EvalSpecularGGX(N, V, L, F0, F90, roughness) * lightColor;
        if (coatStrength > 0.0f)
        {
            float coatF;
            const float coatSpecular = KromClearcoatSpecular(coatN, V, L, coatRoughness, coatStrength, coatF);
            lightDiffuse *= 1.0f - coatF;
            lightSpecular *= 1.0f - coatF;
            totalCoatSpecular += coatSpecular * lightColor;
        }
        totalDirectDiffuse += lightDiffuse;
        totalDirectSpecular += lightSpecular;
    }

    // One BRDF LUT read for multi-scatter compensation and the IBL specular.
    // The compensation is a per-pixel factor, so applying it to the sum equals
    // applying it per light (the coat lobe stays uncompensated as before).
    float3 energyCompensation = float3(1.0f, 1.0f, 1.0f);
    float2 brdfLut = float2(0.0f, 0.0f);
#ifdef KROM_IBL
    const bool iblSpecularActive = !(debugFlags & (DBG_DISABLE_IBL | DBG_DISABLE_IBL_SPEC));
    if (shadingMultiScatter || iblSpecularActive)
        brdfLut = tBRDFLut.SampleLevel(sClamp, float2(NoV, reflectionRoughness), 0).rg;
    if (shadingMultiScatter)
        energyCompensation = KromEnergyCompensation(F0, brdfLut);
#endif
    totalDirectSpecular = totalDirectSpecular * energyCompensation + totalCoatSpecular;

    // The direct lights come before the indirect terms below: values of that
    // block are then not kept in registers across the light loop, whose shadow
    // lookups need the most (Vulkan on NVIDIA ran out of registers).
    float3 iblDiffuse = float3(0.0f, 0.0f, 0.0f);
    float3 iblSpecular = float3(0.0f, 0.0f, 0.0f);
    float3 iblSpecularWeight = float3(0.0f, 0.0f, 0.0f);
    // Diffuse irradiance of the probe/IBL path (pbr_gi.hlsl compares the GI with it).
    float3 giBaseIrradiance = ambientColor.rgb * ambientColor.a * PI;
LocalProbeIBL localProbes;
    localProbes.irradiance = float3(0.0f, 0.0f, 0.0f);
    localProbes.specular = float3(0.0f, 0.0f, 0.0f);
    localProbes.remaining = 1.0f;
    localProbes.firstProbe = -1;
#ifdef KROM_IBL
    if (debugFlags & DBG_DISABLE_IBL)
    {
        iblDiffuse = ambientColor.rgb * ambientColor.a * albedoValue;
    }
    else
    {
        // Local probes: blended in priority order, the rest from the global IBL.
        float3 irradiance = tIBLIrradiance.Sample(sClamp, N).rgb;
        if (probeCount != 0u)
        {
            const float3 probeR = reflect(-V, N);
            localProbes = EvaluateLocalProbes(IN.positionWS, N, probeR, reflectionRoughness,
                                              ReflectionMipBias(probeR, reflect(-V, geomN)));
            irradiance = localProbes.irradiance + irradiance * localProbes.remaining;
        }
        // Lambert: irradiance E times albedo / pi, as for the direct light.
        iblDiffuse = kD_a * albedoValue * irradiance / PI;
        giBaseIrradiance = irradiance;
        if (!(debugFlags & DBG_DISABLE_IBL_SPEC))
        {
            float3 R = reflect(-V, N);
            float3 prefilt = SamplePrefilteredIBL(R, reflectionRoughness, ReflectionMipBias(R, reflect(-V, geomN)));
            if (probeCount != 0u)
                prefilt = localProbes.specular + prefilt * localProbes.remaining;
            // The LUT already holds the Fresnel term over NoV (split sum): F0, not F_a.
            iblSpecularWeight = (F0 * brdfLut.x + F90 * brdfLut.y) * energyCompensation;
            iblSpecular = prefilt * iblSpecularWeight;
        }
    }
#else
    iblDiffuse = ambientColor.rgb * ambientColor.a * albedoValue;
#endif
    // Surface cache GI (pbr_gi.hlsl): its irradiance replaces the probe/IBL
    // irradiance of the diffuse term (never added on top: the cache holds sky,
    // probes and bounced light). giStrength blends between both for comparing.
    float3 giIrradiance = float3(0.0f, 0.0f, 0.0f);
    float giCoverage = 0.0f;
    const bool giApplied = KromSampleGI(IN.positionCS.xy, IN.positionWS, geomN, giIrradiance, giCoverage);
    float giSpecularScale = 1.0f;
    float giCoatScale = 1.0f;
    if (giApplied)
    {
        // Same weight as the path it replaces: Lambert with kD under IBL, the
        // plain ambient term (albedo * E / pi, E = pi * ambient) without it.
#ifdef KROM_IBL
        const float3 giDiffuseWeight = kD_a * albedoValue;
#else
        const float3 giDiffuseWeight = albedoValue;
#endif
        iblDiffuse = max(lerp(iblDiffuse, giDiffuseWeight * giIrradiance / PI, giStrength), 0.0f);
        // Where the cache sees less light than the probe/IBL path (an enclosed
        // room, under an overhang) the environment reflection is occluded alike.
        giSpecularScale = KromGiSpecularScale(giIrradiance, giBaseIrradiance, giStrength, reflectionRoughness);
        giCoatScale = KromGiSpecularScale(giIrradiance, giBaseIrradiance, giStrength, coatRoughness);
        iblSpecular *= giSpecularScale;
    }
    // Clear coat: its own reflection on top, the base IBL attenuated by 1 - Fc.
    float3 coatIBL = float3(0.0f, 0.0f, 0.0f);
#ifdef KROM_IBL
    if (coatStrength > 0.0f && !(debugFlags & DBG_DISABLE_IBL))
    {
        if (!(debugFlags & DBG_DISABLE_IBL_SPEC))
        {
            const float3 coatR = reflect(-V, coatN);
            float3 coatPrefilt = SamplePrefilteredIBL(coatR, clamp(clearcoatRoughness, 0.04f, 1.0f), 0.0f);
            if (probeCount != 0u)
            {
                const LocalProbeIBL coatProbes = EvaluateLocalProbes(IN.positionWS, coatN, coatR, clamp(clearcoatRoughness, 0.04f, 1.0f),
                                                                     0.0f);
                coatPrefilt = coatProbes.specular + coatPrefilt * coatProbes.remaining;
            }
            coatIBL = coatPrefilt * coatFv;
        }
        iblDiffuse *= 1.0f - coatFv;
        iblSpecular *= 1.0f - coatFv;
        iblSpecularWeight *= 1.0f - coatFv;
    }
#endif
    float3 ambientIBL = (iblDiffuse + iblSpecular) * ao;

    // GTAO only modulates indirect light. An unbound AO slot leaves it unchanged.
    float gtaoFactor = 1.0f;
    float3 gtaoDiffuse = float3(1.0f, 1.0f, 1.0f);
    if (gtaoEnabled != 0u && !(debugFlags & DBG_DISABLE_GTAO) && !(debugFlags & DBG_DISABLE_AO))
    {
        uint width, height;
        gtaoAO.GetDimensions(width, height);
        const uint2 pixel = uint2(IN.positionCS.xy);
        const float rawAO = all(pixel < uint2(width, height)) ? gtaoAO.Load(int3(pixel, 0)).r : 1.0f;
        gtaoFactor   = lerp(1.0f, rawAO, saturate(gtaoIntensity));
        // Multi-bounce (Jimenez et al. 2016): bright albedo gets back part of the
        // light the occluders reflect, so diffuse AO darkens less and keeps its tint.
        gtaoDiffuse  = GtaoMultiBounce(gtaoFactor, albedoValue);
        ambientIBL   = iblDiffuse * ao * gtaoDiffuse + iblSpecular * (ao * gtaoFactor);
    }

    // Specular occlusion (krom-probes switch): the specular IBL gets its own
    // factor from AO, roughness and NoV instead of the diffuse AO factor.
    float specularOcclusion = ao * gtaoFactor;
    if (probeSpecularOcclusionEnabled)
    {
        specularOcclusion = ComputeSpecularOcclusion(NoV, ao * gtaoFactor, reflectionRoughness);
        ambientIBL = iblDiffuse * ao * gtaoDiffuse + iblSpecular * specularOcclusion;
    }

    // The coat reflection takes the same specular occlusion as the base; SSR
    // replaces only the base reflection (KromStoreSsrInputs below).
    ambientIBL += coatIBL * (specularOcclusion * giCoatScale);

    float3 emissiveColor = emissiveFactor.rgb;
#ifdef KROM_EMISSIVE_MAP
    emissiveColor *= emissive.Sample(sLinear, uv).rgb;
#endif
#ifdef KROM_MATERIAL_GRAPH
    if (graphOutputs.y >= 0.0)
        emissiveColor = graphEmission * emissiveFactor.rgb;
#endif

    float3 finalColor = ambientIBL + totalDirectDiffuse + totalDirectSpecular + emissiveColor;
    if (debugFlags & DBG_VIEW_NORMALS)     return float4(N * 0.5f + 0.5f, 1.0f);
    if (debugFlags & DBG_VIEW_NOL)         return float4(firstNoL.xxx, 1.0f);
    if (debugFlags & DBG_VIEW_ROUGHNESS)   return float4(roughness.xxx, 1.0f);
    if (debugFlags & DBG_VIEW_METALLIC)    return float4(metallic.xxx, 1.0f);
    if (debugFlags & DBG_VIEW_AO)          return float4(ao.xxx, 1.0f);
    if (debugFlags & DBG_VIEW_SHADOW)      return float4(firstShadowVisibility.xxx, 1.0f);
    if (debugFlags & DBG_VIEW_DIRECT_DIFF) return float4(totalDirectDiffuse, 1.0f);
    if (debugFlags & DBG_VIEW_DIRECT_SPEC) return float4(min(totalDirectSpecular, 65504.0f), 1.0f);
    if (debugFlags & DBG_VIEW_IBL_DIFF)    return float4(iblDiffuse, 1.0f);
    if (debugFlags & DBG_VIEW_IBL_SPEC)    return float4(iblSpecular, 1.0f);
    if (debugFlags & DBG_VIEW_FRESNEL_F0)  return float4(F0, 1.0f);
    if (debugFlags & DBG_VIEW_GTAO)        return float4(gtaoFactor.xxx, 1.0f);
    if (debugFlags & DBG_VIEW_CONTACT_SHADOW) return float4(KromContactDebug(contacts).xxx, 1.0f);
#if !defined(KROM_SHADOWS_NONE)
    if (debugFlags & DBG_VIEW_SHADOW_CASCADE)
        return float4(KromShadowCascadeDebugColor(dbgShadowCascade, dbgShadowPosLCS,
                                                  shadowViews[dbgShadowViewIndex].rect, dbgShadowVisibility), 1.0f);
#endif
    if (probeDebugView == 1u) return float4(LocalProbeDebugColor(localProbes.firstProbe), 1.0f);
    if (probeDebugView == 2u) return float4((1.0f - localProbes.remaining).xxx, 1.0f);
    if (probeDebugView == 3u) return float4(specularOcclusion.xxx, 1.0f);
    if (giDebugView == 1u) return float4(giIrradiance / PI, 1.0f);
    if (giDebugView == 2u) return float4(iblDiffuse * ao * gtaoDiffuse, 1.0f);
    if (giDebugView == 3u) return float4(KromGiCoverageColor(giApplied, giCoverage), 1.0f);
    if (giDebugView == 4u) return float4(giSpecularScale.xxx, 1.0f);
#ifdef KROM_SSR_OUTPUT
    // Specular environment light as added above (incl. specular occlusion).
    KromStoreSsrInputs(N, reflectionRoughness, iblSpecularWeight * specularOcclusion, iblSpecular * specularOcclusion);
#endif
    return float4(KromSceneColor(finalColor), opacity);
#endif // KROM_DEPTH_PREPASS
}

KROM_PBR_SSR_MAIN(PSInput)

#ifdef KROM_SHADOW_MASK_PASS
// Shadow mask pass: after the depth prepass, the visibility of the shadow
// lights that have a channel for every pixel, with the opaque pass's
// own shadow code (KromEvaluateLightShadow). Position, its change per
// pixel and the face normal come from the prepass depth (sample 0 with MSAA), as in
// Unreal's forward shadow projection; the opaque pass uses the interpolated
// position and vertex normal instead. The depth takes the mask's own slot
// (TexSlots::ShadowMask), which this pass does not read.
#ifdef KROM_SHADOW_MASK_MSAA
Texture2DMS<float> shadowMaskDepth : register(t23);
#else
Texture2D<float>   shadowMaskDepth : register(t23);
#endif

float MaskDepthAt(int2 pixel, int2 size)
{
    pixel = clamp(pixel, int2(0, 0), size - 1);
#ifdef KROM_SHADOW_MASK_MSAA
    return shadowMaskDepth.Load(pixel, 0);
#else
    return shadowMaskDepth.Load(int3(pixel, 0));
#endif
}

float3 MaskPositionAt(float2 samplePos, float depth, float2 size)
{
    const float2 uv = samplePos / size;
    const float4 h = mul(invViewProjMatrix, float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f));
    return h.xyz / max(abs(h.w), 1e-6f);
}

// Change of the world position per pixel along one screen axis, from the side
// of the pixel that lies on its surface: depth is linear on the screen across a
// plane, so that side is the one whose two pixels lead on to this one. The
// derivatives of the pixel quad cross the edge of an object instead, and the
// normal made from them pushed shadow rays into the surface (dark outlines).
float3 MaskPositionStep(int2 pixel, int2 axis, float2 samplePos, float3 position, float depth, int2 size)
{
    const float before = MaskDepthAt(pixel - axis, size);
    const float before2 = MaskDepthAt(pixel - axis * 2, size);
    const float after = MaskDepthAt(pixel + axis, size);
    const float after2 = MaskDepthAt(pixel + axis * 2, size);
    // A side that leaves the image says nothing.
    const float errorBefore = any(pixel - axis * 2 < 0) ? 1e30f : abs(2.0f * before - before2 - depth);
    const float errorAfter = any(pixel + axis * 2 >= size) ? 1e30f : abs(2.0f * after - after2 - depth);
    const bool useAfter = errorAfter < errorBefore;
    const float3 other = MaskPositionAt(samplePos + (useAfter ? float2(axis) : -float2(axis)),
                                        useAfter ? after : before, float2(size));
    return useAfter ? other - position : position - other;
}

struct MaskOutput
{
    float4 mask : SV_Target0;
#ifdef KROM_SHADOW_RAY
    // For the denoiser (shadow_denoise.hlsl); not bound without one.
    float4 penumbra : SV_Target1;   // per channel: soft light and its width (shadow_penumbra_code.hlsl)
    float2 surface  : SV_Target2;   // x: device depth (0 = sky), y: packed face normal
#endif
};

#ifdef KROM_SHADOW_RAY
#include "shadow_penumbra_code.hlsl"
// Octahedral, 12 bits per axis: exact in a 32 bit float.
float KromPackMaskNormal(float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    float2 e = n.xy;
    if (n.z < 0.0f)
        e = (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    const float2 q = floor(saturate(e * 0.5f + 0.5f) * 4095.0f + 0.5f);
    return q.x * 4096.0f + q.y;
}
#endif

MaskOutput main(float4 positionCS : SV_POSITION)
{
    const int2 pixel = int2(positionCS.xy);
    // The depth belongs to the sample's own position: with MSAA sample 0 is
    // off the pixel centre, and reconstructing it at the centre put the
    // receiver in front of or behind the surface (self shadowing on walls seen
    // at a grazing angle).
#ifdef KROM_SHADOW_MASK_MSAA
    uint depthWidth, depthHeight, depthSamples;
    shadowMaskDepth.GetDimensions(depthWidth, depthHeight, depthSamples);
    const float depth = shadowMaskDepth.Load(pixel, 0);
    const float2 samplePos = float2(pixel) + 0.5f + shadowMaskDepth.GetSamplePosition(0);
#else
    uint depthWidth, depthHeight;
    shadowMaskDepth.GetDimensions(depthWidth, depthHeight);
    const float depth = shadowMaskDepth.Load(int3(pixel, 0));
    const float2 samplePos = float2(pixel) + 0.5f;
#endif
    const int2 depthSize = int2(depthWidth, depthHeight);
    const float3 positionWS = MaskPositionAt(samplePos, depth, float2(depthSize));

    gKromShadowPixelPos = positionCS.xy;
    gKromShadowDpdx = MaskPositionStep(pixel, int2(1, 0), samplePos, positionWS, depth, depthSize);
    gKromShadowDpdy = MaskPositionStep(pixel, int2(0, 1), samplePos, positionWS, depth, depthSize);
    float3 geomN = cross(gKromShadowDpdy, gKromShadowDpdx);
    const float geomLen = length(geomN);
    geomN = geomLen > 1e-12f ? geomN / geomLen : float3(0.0f, 1.0f, 0.0f);
    if (dot(geomN, cameraPositionWS.xyz - positionWS) < 0.0f)
        geomN = -geomN;

    float4 result = float4(1.0f, 1.0f, 1.0f, 1.0f);
    MaskOutput o;
    o.mask = result;
#ifdef KROM_SHADOW_RAY
    o.penumbra = 0.0f;
    o.surface = float2(max(depth, 0.0f), KromPackMaskNormal(geomN));
#endif
    if (depth <= 0.0f || (debugFlags & DBG_DISABLE_SHADOWS))   // sky: reversed depth, far = 0
        return o;

    // Every shadow light writes its channel where it reaches; lights sharing a
    // channel never reach the same pixel, min only guards the seam.
    [loop]
    for (uint shadowIndex = 0u; shadowIndex < shadowBufferLightCount; ++shadowIndex)
    {
        const int channel = KromShadowMaskChannel(shadowLights[shadowIndex]);
        if (channel < 0 || channel > 3)
            continue;
        const uint lightIndex = (uint)(shadowLights[shadowIndex].meta.x + 0.5f);
        const GpuLightData light = forwardPlusLights[lightIndex];
        const float type = light.params.w;
        if (type > 2.5f)
        {
            KromRect panel = KromAreaRect(light.positionWS.xyz - positionWS, light.directionWS, light.params.xyz, light.positionWS.w);
            if (panel.window <= 0.0f) continue;
        }
        float3 L = float3(0.0f, 1.0f, 0.0f);
        if (type < 0.5f)
        {
            L = SafeNormalize(-light.positionWS.xyz);
        }
        else
        {
            const float3 toL = light.positionWS.xyz - positionWS;
            const float dist = length(toL);
            L = (dist > 1e-5f) ? (toL / dist) : float3(0.0f, 1.0f, 0.0f);
            // Outside the light's reach (or cone) the shadow does not matter.
            float atten = CalcAttenuation(dist, light.params.z);
            if (type > 1.5f && type < 2.5f)
                atten *= CalcSpotAttenuation(L, SafeNormalize(light.directionWS.xyz), light.params.x, light.params.y);
            if (atten <= 0.0f)
                continue;
        }
        gKromShadowToLight = L;
        // The mask reconstructs its receiver plane from neighbouring depths.
        // At near-normal incidence both raster slope bias and 1-N.L vanish,
        // exposing self-shadowing on curved surfaces in coarse sun cascades.
        // Retain the configured texel offset there, fading out at oblique angles.
        gMaskSunOffset = type < 0.5f ? saturate(dot(geomN, L)) : 0.0f;
        uint dbgCascade;
        float4 dbgPosLCS;
        uint dbgViewIndex;
        const float visibility = KromEvaluateLightShadow(shadowIndex, light, type, positionWS, geomN, L,
                                                         dbgCascade, dbgPosLCS, dbgViewIndex);
#ifdef KROM_SHADOW_RAY
        if (shadowLights[shadowIndex].params.w > 0.5f && shadowLights[shadowIndex].params.y > 0.0f)
        {
            const float code = KromEncodePenumbra(shadowLights[shadowIndex].extra.z, gKromShadowRayPenumbra);
            o.penumbra = float4(channel == 0 ? code : o.penumbra.x, channel == 1 ? code : o.penumbra.y,
                                channel == 2 ? code : o.penumbra.z, channel == 3 ? code : o.penumbra.w);
        }
        gKromShadowRayPenumbra = 0.0f;
#endif
        // Per component: a dynamic index would make fxc unroll the loop.
        if (channel == 0)      result.x = min(result.x, visibility);
        else if (channel == 1) result.y = min(result.y, visibility);
        else if (channel == 2) result.z = min(result.z, visibility);
        else                   result.w = min(result.w, visibility);
    }
    o.mask = result;
    return o;
}
#endif
