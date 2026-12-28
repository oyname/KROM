// =============================================================================
// KROM Engine - shaders/krom_particle.hlsl
// Building blocks for fragment shaders of particles: the built-in ones
// (particle.ps.hlsl) and your own (a .mat file with the template "custom").
// See doc/PARTICLE_MATERIALS.md.
//
//   #include "krom_particle.hlsl"
//
//   float4 main(KromParticleInput IN) : SV_TARGET
//   {
//       const float4 image = KromParticleImage(IN);
//       const float3 rgb = IN.color.rgb * image.rgb * KromParticleLight(IN);
//       return KromParticleOutput(IN, rgb, IN.color.a * image.a * KromParticleSoftEdge(IN));
//   }
//
// Taken registers: b0, b3, s0..s3, t4, t5, t8, t10..t12, t14, t15, t18, t19, t22.
// Free for your own textures: t0..t3, t6, t7, t9, t13, t16, t17, t20, t21, t23.
// With #define KROM_PARTICLE_SURFACE before the include t6 is taken too, for the
// reflections of KromParticleSurfaceLight.
// Parameters go into cbuffer PerMaterial : register(b2).
// =============================================================================
#ifndef KROM_PARTICLE_HLSL
#define KROM_PARTICLE_HLSL

#include "krom_platform.hlsl"

struct KromParticleInput
{
    float4 positionCS : SV_POSITION;
    float3 positionWS : TEXCOORD1;
    float3 normalWS   : TEXCOORD2;   // bent over the image like a ball
    float2 texCoord   : TEXCOORD0;   // for the textures of the material
    float2 imageUV    : TEXCOORD4;   // for the image of the emitter (its frame)
    float4 color      : COLOR0;      // linear color over lifetime times intensity, opacity
    float4 particle   : TEXCOORD3;   // x age 0..1, y random number 0..1, z soft distance, w above 0.5 = light, 2 = only through a material
    float3 nextImage  : TEXCOORD5;   // xy place in the next frame, z how far it is faded in
    float3 positionOS : TEXCOORD6;   // place on the image (-0.5..0.5, y up, z 0), sphere or model; -z = forward of the emitter
};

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
    float4       timeData;   // x = time in seconds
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
    float4       featureParams[9];
};

// ParticlePassConstants in addons/particles/ParticleRenderer.cpp.
cbuffer ParticlePass : register(b3)
{
    float4x4 particleViewProjection;
    float4   particleDepthParams;   // z and w rows of the projection: zz, wz, zw, ww
    uint     particleBlendMode;     // ParticleBlendMode
    uint     particleSceneFlags;    // KROM_PARTICLE_SCENE_*
    uint     particleFirstInstance;
    float    _particlePad;
};

static const uint KROM_PARTICLE_BLEND_ALPHA         = 0u;
static const uint KROM_PARTICLE_BLEND_ADDITIVE      = 1u;
static const uint KROM_PARTICLE_BLEND_PREMULTIPLIED = 2u;
static const uint KROM_PARTICLE_BLEND_MULTIPLY      = 3u;

static const uint KROM_PARTICLE_SCENE_DEPTH  = 1u;
static const uint KROM_PARTICLE_SCENE_FRAME  = 2u;
static const uint KROM_PARTICLE_SCENE_SHADOW = 4u;
static const uint KROM_PARTICLE_SCENE_TILES  = 8u;
static const uint KROM_PARTICLE_SCENE_SKY    = 16u;
static const uint KROM_PARTICLE_SCENE_SPECULAR = 32u;

SamplerState sLinear : register(s0);   // repeats
SamplerState sClamp  : register(s1);

Texture2D        tParticleImage : register(t8);
Texture2D<float> tParticleSceneDepth : register(t22);

// Image of the emitter at this pixel (the soft disc without one).
float4 KromParticleImage(KromParticleInput IN)
{
    float4 image = tParticleImage.Sample(sClamp, IN.imageUV);
    const float2 dx = ddx(IN.nextImage.xy), dy = ddy(IN.nextImage.xy);
    [branch]
    if (IN.nextImage.z > 0.0f)
    {
        const float4 next = tParticleImage.SampleGrad(sClamp, IN.nextImage.xy, dx, dy);
        const float alpha = lerp(image.a, next.a, IN.nextImage.z);
        // Clear parts have no color of their own that could shine through,
        // except in premultiplied images.
        float3 rgb = lerp(image.rgb, next.rgb, IN.nextImage.z);
        if (particleBlendMode != KROM_PARTICLE_BLEND_PREMULTIPLIED)
            rgb = lerp(image.rgb * image.a, next.rgb * next.a, IN.nextImage.z) / max(alpha, 1e-5f);
        image = float4(rgb, alpha);
    }
    return image;
}

float KromParticleViewDepth(float depth)
{
    // clip.z = zz * z + wz, clip.w = zw * z + ww, depth = clip.z / clip.w
    const float d = depth * particleDepthParams.z - particleDepthParams.x;
    return abs((particleDepthParams.y - depth * particleDepthParams.w) / (abs(d) > 1e-12f ? d : 1e-12f));
}

// 0 where the particle touches the scene, 1 from the soft distance on.
float KromParticleSoftEdge(KromParticleInput IN)
{
    float fade = 1.0f;
    [branch]
    if (IN.particle.z > 0.0f && (particleSceneFlags & KROM_PARTICLE_SCENE_DEPTH) != 0u)
    {
        const float depth = tParticleSceneDepth.Load(int3(int2(IN.positionCS.xy), 0));
        if (depth > 0.0f)   // 0 = nothing behind (reversed depth)
            fade = saturate((KromParticleViewDepth(depth) - KromParticleViewDepth(IN.positionCS.z)) / IN.particle.z);
    }
    return fade;
}

#ifndef KROM_PARTICLE_NO_LIGHT

KROM_BUFFER_SRV(StructuredBuffer<GpuLightData>, forwardPlusLights, 10);
KROM_BUFFER_SRV(StructuredBuffer<uint4>, forwardPlusTileHeaders, 11);
KROM_BUFFER_SRV(StructuredBuffer<uint>, forwardPlusLightIndices, 12);

struct GpuShadowLightData
{
    float4 meta;     // light index, bias, normal bias, strength
    float4 extra;    // first view, view count, distance, cascade lambda
    float4 params;
};
struct GpuShadowViewData
{
    float4   rect;
    float4x4 viewProj;
};
KROM_BUFFER_SRV(StructuredBuffer<GpuShadowLightData>, shadowLights, 14);
KROM_BUFFER_SRV(StructuredBuffer<GpuShadowViewData>, shadowViews, 15);

Texture2D   shadowMap      : register(t4);
TextureCube tIBLIrradiance : register(t5);

#include "light_attenuation.hlsl"
#include "area_ltc.hlsl"
#define KROM_SHADOW_CSM_LOAD
#include "shadow_csm_lookup.hlsl"
#include "pbr_local_probe.hlsl"

// Shadow of a point or spot light: one soft compare in its shadow map. A
// particle has no surface, so a small step towards the light replaces the bias.
// Lights whose shadow is ray traced have no map: they do not shadow particles.
float KromParticleLocalShadow(float3 positionWS, float3 toLight, float dist, uint lightIndex)
{
    // The buffers hold every shadow light, the frame block only the first four.
    const bool buffers = (particleSceneFlags & KROM_PARTICLE_SCENE_TILES) != 0u;
    const uint entries = buffers ? shadowBufferLightCount : min(shadowLightCount, 4u);
    const uint views = buffers ? shadowBufferViewCount : min(shadowViewCount, 16u);
    [loop]
    for (uint s = 0u; s < entries; ++s)
    {
        float4 meta, extra;
        [branch]
        if (buffers)
        {
            meta = shadowLights[s].meta;
            extra = shadowLights[s].extra;
        }
        else
        {
            meta = shadowLightMeta[min(s, 3u)];
            extra = shadowLightExtra[min(s, 3u)];
        }
        if ((uint)(meta.x + 0.5f) != lightIndex)
            continue;
        uint view = (uint)(extra.x + 0.5f);
        const uint viewCount = (uint)(extra.y + 0.5f);
        if (viewCount == 0u)
            return 1.0f;
        if (viewCount >= 6u)
        {
            const float3 d = -toLight;
            const float3 axis = abs(d);
            view += (axis.x >= axis.y && axis.x >= axis.z) ? (d.x >= 0.0f ? 0u : 1u)
                  : (axis.y >= axis.z ? (d.y >= 0.0f ? 2u : 3u) : (d.z >= 0.0f ? 4u : 5u));
        }
        if (view >= views)
            return 1.0f;
        float4 rect;
        float4x4 viewProj;
        [branch]
        if (buffers)
        {
            rect = shadowViews[view].rect;
            viewProj = shadowViews[view].viewProj;
        }
        else
        {
            rect = shadowViewRect[min(view, 15u)];
            viewProj = shadowViewProjArray[min(view, 15u)];
        }
        const float3 p = positionWS + toLight * min(0.03f, 0.25f * dist);
        const float4 clip = mul(viewProj, float4(p, 1.0f));
        if (clip.w <= 1e-6f)
            return 1.0f;
        const float3 ndc = clip.xyz / clip.w;
        if (abs(ndc.x) > 1.0f || abs(ndc.y) > 1.0f || ndc.z <= 0.0f)
            return 1.0f;
        const float atlasSize = 1.0f / max(shadowTexelSize, 1e-8f);
        const float2 localUv = float2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f);
        const float2 texelPos = (rect.xy + localUv * rect.zw) * atlasSize - 0.5f;
        const int2 texelMin = int2(rect.xy * atlasSize);
        const int2 texelMax = int2((rect.xy + rect.zw) * atlasSize) - 1;
        const int2 base = int2(floor(texelPos));
        const float2 f = frac(texelPos);
        const float cmp = min(ndc.z, 0.9999f);
        const float c00 = KromCsmLoadCompare(base, texelMin, texelMax, cmp);
        const float c10 = KromCsmLoadCompare(base + int2(1, 0), texelMin, texelMax, cmp);
        const float c01 = KromCsmLoadCompare(base + int2(0, 1), texelMin, texelMax, cmp);
        const float c11 = KromCsmLoadCompare(base + int2(1, 1), texelMin, texelMax, cmp);
        return lerp(1.0f, lerp(lerp(c00, c10, f.x), lerp(c01, c11, f.x), f.y), saturate(meta.w));
    }
    return 1.0f;
}

#ifdef KROM_PARTICLE_SURFACE
TextureCube tIBLPrefiltered : register(t6);
#ifndef PI
#define PI 3.14159265f
#endif
#include "pbr_specular.hlsl"
#endif

// The light of the scene on this pixel. surface false: soft, passing through the
// particle; true: as on a mesh, with gloss (needs KROM_PARTICLE_SURFACE).
void KromParticleSceneLight(KromParticleInput IN, float3 N, bool surface, float3 F0, float F90, float roughness, float occlusion,
                            out float3 diffuseLight, out float3 specularLight)
{
#ifdef KROM_PARTICLE_SURFACE
    const float3 V = normalize(cameraPositionWS.xyz - IN.positionWS);
    const float NoV = max(dot(N, V), 1e-4f);
#endif
    diffuseLight = float3(0.0f, 0.0f, 0.0f);
    specularLight = float3(0.0f, 0.0f, 0.0f);
    const float3 P = IN.positionWS;
    const bool shadows = (particleSceneFlags & KROM_PARTICLE_SCENE_SHADOW) != 0u && shadowCascadeCount != 0u &&
                         (debugFlags & (1u << 2)) == 0u;

    const bool tiles = (particleSceneFlags & KROM_PARTICLE_SCENE_TILES) != 0u;
    uint firstIndex = 0u;
    uint count = min(lightCount, 7u);
    [branch]
    if (tiles)
    {
        const uint2 tileCount = max((uint2(screenSize.xy) + 15u) / 16u, uint2(1u, 1u));
        const uint2 tile = min(uint2(IN.positionCS.xy) / 16u, tileCount - 1u);
        const uint4 header = forwardPlusTileHeaders[tile.y * tileCount.x + tile.x];
        firstIndex = header.x;
        count = header.z;
    }

    [loop]
    for (uint i = 0u; i < count; ++i)
    {
        uint index = i;
        GpuLightData light;
        [branch]
        if (tiles)
        {
            index = forwardPlusLightIndices[firstIndex + i];
            light = forwardPlusLights[index];
        }
        else
            light = lights[min(i, 6u)];

        const float type = light.params.w;
        KromRect rect = (KromRect)0;
        [branch] if (type > 2.5f)
        {
            rect = KromAreaRect(light.positionWS.xyz - IN.positionWS, light.directionWS, light.params.xyz, light.positionWS.w);
            if (rect.window <= 0.0f) continue;
        }
        float3 L;
        float atten = 1.0f;
        float dist = 1.0f;
        if (type < 0.5f)
            L = normalize(-light.positionWS.xyz);
        else
        {
            const float3 toLight = light.positionWS.xyz - P;
            dist = max(length(toLight), 1e-4f);
            L = toLight / dist;
            // Particles fly through lights: no blinding spot inside 0.3 m.
            atten = KromDistanceAttenuation(max(dist, 0.3f), light.params.z);
            if (type > 1.5f && type < 2.5f)
                atten *= KromSpotAttenuation(L, normalize(light.directionWS.xyz), light.params.x, light.params.y);
        }
        if (atten <= 0.0f)
            continue;
        float visibility = 1.0f;
        [branch]
        if (shadows)
        {
            bool inside = false;
            [branch]
            if (type < 0.5f)
                visibility = KromCsmVisibilityLoad(P, L, L, index, inside);
            else
                visibility = KromParticleLocalShadow(P, L, dist, index);
        }
        [branch] if (type > 2.5f)
        {
            float3 radiance = light.colorIntensity.rgb * light.colorIntensity.w * visibility;
            float areaDiffuse = KromAreaDiffuse(rect, N);
            diffuseLight += radiance * areaDiffuse;
#ifdef KROM_PARTICLE_SURFACE
            if (surface)
                specularLight += radiance * KromAreaSpecular(rect, N, V, roughness, F0, F90);
#endif
            continue;
        }
        const float diffuse = surface ? saturate(dot(N, L)) : 0.5f + 0.5f * dot(N, L);
        diffuseLight += light.colorIntensity.rgb * (light.colorIntensity.w * atten * visibility * diffuse / 3.14159265f);
#ifdef KROM_PARTICLE_SURFACE
        [branch]
        if (surface && diffuse > 0.0f)
        {
            const float3 H = normalize(V + L);
            const float a2 = roughness * roughness * roughness * roughness;
            const float shadowing = diffuse * sqrt(NoV * NoV * (1.0f - a2) + a2) + NoV * sqrt(diffuse * diffuse * (1.0f - a2) + a2);
            specularLight += light.colorIntensity.rgb * (light.colorIntensity.w * atten * visibility * diffuse) *
                (D_GGX(N, H, saturate(dot(N, H)), roughness) * 0.5f / max(shadowing, 1e-5f)) * F_Schlick(saturate(dot(V, H)), F0, F90);
        }
#endif
    }

    float3 ambient = ambientColor.rgb * ambientColor.a;
    [branch]
    if ((particleSceneFlags & KROM_PARTICLE_SCENE_SKY) != 0u && (debugFlags & (1u << 1)) == 0u)   // DBG_DISABLE_IBL
    {
        float3 irradiance = tIBLIrradiance.SampleLevel(sClamp, N, 0.0f).rgb;
        [branch]
        if (probeCount != 0u)
        {
            const LocalProbeIBL probes = EvaluateLocalProbes(P, N, N, 1.0f, 0.0f);
            irradiance = probes.irradiance + irradiance * probes.remaining;
        }
        ambient = irradiance / 3.14159265f;
    }
    diffuseLight += ambient * occlusion;
#ifdef KROM_PARTICLE_SURFACE
    [branch]
    if (surface && (particleSceneFlags & KROM_PARTICLE_SCENE_SPECULAR) != 0u && (debugFlags & ((1u << 1) | (1u << 0))) == 0u)
    {
        const float3 R = reflect(-V, N);
        float3 reflection = tIBLPrefiltered.SampleLevel(sClamp, R, roughness * max(iblPrefilterLevels - 1.0f, 0.0f)).rgb;
        [branch]
        if (probeCount != 0u)
        {
            const LocalProbeIBL probes = EvaluateLocalProbes(P, N, R, roughness, 0.0f);
            reflection = probes.specular + reflection * probes.remaining;
        }
        // Environment BRDF, analytic fit (Karis, "Physically Based Shading on Mobile").
        const float4 r = roughness * float4(-1.0f, -0.0275f, -0.572f, 0.022f) + float4(1.0f, 0.0425f, 1.04f, -0.04f);
        const float a = min(r.x * r.x, exp2(-9.28f * NoV)) * r.x + r.y;
        specularLight += reflection * occlusion * (F0 * (-1.04f * a + r.z) + F90 * (1.04f * a + r.w));
    }
#endif
}

// Light that reaches the particle, for a white one. Light passes through smoke
// and dust, so the side turned away is not black (half Lambert).
float3 KromParticleLightAlways(KromParticleInput IN)
{
    if ((particleSceneFlags & KROM_PARTICLE_SCENE_FRAME) == 0u)
        return float3(1.0f, 1.0f, 1.0f);
    const float n2 = dot(IN.normalWS, IN.normalWS);
    const float3 N = n2 > 1e-8f ? IN.normalWS * rsqrt(n2) : float3(0.0f, 1.0f, 0.0f);
    float3 diffuseLight, specularLight;
    KromParticleSceneLight(IN, N, false, float3(0.0f, 0.0f, 0.0f), 0.0f, 1.0f, 1.0f, diffuseLight, specularLight);
    return diffuseLight;
}

// The same, but white for an emitter without material that is not lit.
float3 KromParticleLight(KromParticleInput IN)
{
    float3 light = float3(1.0f, 1.0f, 1.0f);
    [branch]
    if (IN.particle.w > 0.5f)
        light = KromParticleLightAlways(IN);
    return light;
}

#ifdef KROM_PARTICLE_SURFACE
struct KromParticleSurface
{
    float3 albedo;
    float  metallic;
    float  roughness;
    float  specular;     // 0.5 = plastic, stone, wood
    float  occlusion;    // 1 = open; acts on sky and reflections
    float3 normalWS;     // KromParticleNormal
};

// Normal of the particle turned by a normal map. encoded: the sampled texel, uv: where
// it was sampled. strength below 0: green points up (OpenGL).
float3 KromParticleNormal(KromParticleInput IN, float4 encoded, float2 uv, float strength)
{
    const float n2 = dot(IN.normalWS, IN.normalWS);
    float3 N = n2 > 1e-8f ? IN.normalWS * rsqrt(n2) : float3(0.0f, 1.0f, 0.0f);
    // The inside of a sphere or model faces the camera as well.
    if (dot(N, cameraPositionWS.xyz - IN.positionWS) < 0.0f)
        N = -N;
    const float2 xy = encoded.xy * 2.0f - 1.0f;   // two channels are enough, some formats store no more
    const float3 mapN = float3(xy * float2(abs(strength), strength), sqrt(saturate(1.0f - dot(xy, xy))));
    const float3 dpx = ddx(IN.positionWS), dpy = ddy(IN.positionWS);
    const float2 dux = ddx(uv), duy = ddy(uv);
    const float side = dux.x * duy.y - dux.y * duy.x < 0.0f ? -1.0f : 1.0f;
    float3 T = (dpx * duy.y - dpy * dux.y) * side;
    float3 B = (dpy * dux.x - dpx * duy.x) * side;
    T -= N * dot(N, T);
    B -= N * dot(N, B);
    const float t2 = dot(T, T), b2 = dot(B, B);
    float3 result = N;
    if (t2 > 1e-20f && b2 > 1e-20f)
        result = normalize(T * (rsqrt(t2) * mapN.x) + B * (rsqrt(b2) * mapN.y) + N * max(mapN.z, 1e-4f));
    return result;
}

// Color of a surface under the light of the scene, with gloss and reflections.
float3 KromParticleSurfaceLight(KromParticleInput IN, KromParticleSurface s)
{
    float3 result = s.albedo;
    [branch]
    if ((particleSceneFlags & KROM_PARTICLE_SCENE_FRAME) != 0u)
    {
        const float roughness = clamp(s.roughness, 0.045f, 1.0f);
        const float metallic = saturate(s.metallic);
        const float3 F0 = KromSpecularF0(s.albedo, metallic, s.specular);
        float3 diffuseLight, specularLight;
        KromParticleSceneLight(IN, s.normalWS, true, F0, KromSpecularF90(metallic, s.specular), roughness, s.occlusion,
                               diffuseLight, specularLight);
        result = KromSceneColor(s.albedo * (1.0f - metallic) * diffuseLight + specularLight);
    }
    return result;
}
#endif

#endif // KROM_PARTICLE_NO_LIGHT

// Result for the blend mode of the emitter. alpha: opacity including all fades.
float4 KromParticleOutput(KromParticleInput IN, float3 rgb, float alpha)
{
    if (particleBlendMode == KROM_PARTICLE_BLEND_MULTIPLY)
        return float4(lerp(float3(1.0f, 1.0f, 1.0f), rgb, saturate(alpha)), 1.0f);
    return float4(rgb, alpha);
}

#endif // KROM_PARTICLE_HLSL
