// =============================================================================
// KROM Engine - shaders/particle.ps.hlsl
// Built-in fragment shader of the particles. Variants (ParticleRenderer.cpp):
//   (none)                 image times color
//   KROM_PARTICLE_SCENE    plus soft edges and the light of the scene
//   KROM_PARTICLE_MATERIAL plus base color and emission of a .mat file
//   KROM_MATERIAL_GRAPH    plus its graph
//   KROM_PARTICLE_SURFACE  plus normal map, metallic, roughness and reflections
// =============================================================================
#ifndef KROM_PARTICLE_SCENE
#define KROM_PARTICLE_NO_LIGHT
#endif
#define KROM_PARTICLE
#include "krom_particle.hlsl"

#ifdef KROM_PARTICLE_MATERIAL
cbuffer PerMaterial : register(b2)
{
    float4 baseColorFactor;
    float4 emissiveFactor;
    float  metallicFactor;
    float  roughnessFactor;
    float  alphaCutoff;          // below 0: no cutout
    int    materialFeatureMask;  // KROM_PARTICLE_MATERIAL_*
    float4 uvTransform;          // scale.xy, offset.xy
    float4 surfaceParams;        // normal strength, occlusion strength, specular
    float4 graphOutputs;
    float4 graphNodes[16];
    float4 graphUV[8];
};
static const int KROM_PARTICLE_MATERIAL_BASE_TEXTURE     = 1;
static const int KROM_PARTICLE_MATERIAL_EMISSIVE_TEXTURE = 2;
static const int KROM_PARTICLE_MATERIAL_OWN_COLOR        = 4;   // the graph uses the particle color itself
Texture2D tAlbedo   : register(t0);
Texture2D tEmissive : register(t3);
#ifdef KROM_PARTICLE_SURFACE
static const int KROM_PARTICLE_MATERIAL_NORMAL_TEXTURE    = 8;
static const int KROM_PARTICLE_MATERIAL_ORM_TEXTURE       = 16;
static const int KROM_PARTICLE_MATERIAL_OCCLUSION_TEXTURE = 32;
Texture2D tNormal    : register(t1);
Texture2D tOrm       : register(t2);
Texture2D tOcclusion : register(t7);
#endif
#include "pbr_material_graph.hlsl"
#endif

float4 main(KromParticleInput IN) : SV_TARGET
{
    const float4 tex = KromParticleImage(IN);
    float3 rgb = IN.color.rgb * tex.rgb;
    float alpha = IN.color.a * tex.a;
    float3 emission = float3(0.0f, 0.0f, 0.0f);
    float cover = IN.color.a;   // what a premultiplied image still has to be multiplied by

#ifdef KROM_PARTICLE_MATERIAL
    float2 uv = IN.texCoord * uvTransform.xy + uvTransform.zw;
#ifdef KROM_MATERIAL_GRAPH
    gKromGraphParticleColor = IN.color.rgb;
    gKromGraphParticle = IN.particle.xy;
    EvaluateMaterialGraph(IN.texCoord, IN.positionWS);
    uv = KromGraphDirectUV(uv, IN.texCoord, uvTransform.xy, uvTransform.zw);
#endif
    float4 albedo = baseColorFactor;
    if ((materialFeatureMask & KROM_PARTICLE_MATERIAL_BASE_TEXTURE) != 0)
        albedo *= tAlbedo.Sample(sLinear, uv);
    float3 glow = emissiveFactor.rgb;
    if ((materialFeatureMask & KROM_PARTICLE_MATERIAL_EMISSIVE_TEXTURE) != 0)
        glow *= tEmissive.Sample(sLinear, uv).rgb;
#ifdef KROM_MATERIAL_GRAPH
    float3 graphEmission;
    ApplyMaterialGraph(albedo, graphEmission);
    if (graphOutputs.x >= 0.0f)
        cover *= albedo.a;
    else
        cover *= baseColorFactor.a;
    if (graphOutputs.y >= 0.0f)
        glow = graphEmission * emissiveFactor.rgb;
#else
    cover *= baseColorFactor.a;
#endif
    const float3 tint = (materialFeatureMask & KROM_PARTICLE_MATERIAL_OWN_COLOR) != 0 ? float3(1.0f, 1.0f, 1.0f) : IN.color.rgb;
    rgb = albedo.rgb * tex.rgb * tint;
    emission = glow * tint;
    clip(albedo.a * tex.a - alphaCutoff);
    alpha *= albedo.a;
#endif

#ifdef KROM_PARTICLE_SCENE
    const float fade = KromParticleSoftEdge(IN);
    alpha *= fade;
    cover *= fade;
#ifdef KROM_PARTICLE_SURFACE
    KromParticleSurface surface;
    surface.albedo = rgb;
    surface.metallic = metallicFactor;
    surface.roughness = roughnessFactor;
    surface.specular = surfaceParams.z;
    surface.occlusion = 1.0f;
    float2 normalUV = uv, ormUV = uv;
#ifdef KROM_MATERIAL_GRAPH
    normalUV = KromGraphNormalUV(uv);
    ormUV = KromGraphOrmUV(uv);
#endif
    if ((materialFeatureMask & KROM_PARTICLE_MATERIAL_ORM_TEXTURE) != 0)
    {
        const float4 orm = tOrm.Sample(sLinear, ormUV);
        surface.occlusion = lerp(1.0f, orm.r, saturate(surfaceParams.y));
        surface.roughness *= orm.g;
        surface.metallic *= orm.b;
    }
    if ((materialFeatureMask & KROM_PARTICLE_MATERIAL_OCCLUSION_TEXTURE) != 0)
        surface.occlusion = lerp(1.0f, tOcclusion.Sample(sLinear, uv).r, saturate(surfaceParams.y));
    float4 normalTexel = float4(0.5f, 0.5f, 1.0f, 1.0f);
    if ((materialFeatureMask & KROM_PARTICLE_MATERIAL_NORMAL_TEXTURE) != 0)
        normalTexel = tNormal.Sample(sLinear, normalUV);
    float normalStrength = surfaceParams.x;
#ifdef KROM_MATERIAL_GRAPH
    surface.metallic = KromGraphMetallic(surface.metallic);
    surface.roughness = KromGraphRoughness(surface.roughness);
    surface.specular = KromGraphSpecular(surface.specular);
    if (KromGraphHasNormal())
    {
        normalTexel = float4(KromGraphNormal() * 0.5f + 0.5f, 1.0f);
        normalStrength = 1.0f;   // applied in the graph
    }
#endif
    surface.normalWS = KromParticleNormal(IN, normalTexel, normalUV, normalStrength);
    rgb = KromParticleSurfaceLight(IN, surface);
#elif !defined(KROM_PARTICLE_MATERIAL)   // a material without surface light shines by itself
    // 2: stands in for a material that is not there (yet), the emitter itself is not lit.
    if (IN.particle.w < 1.5f)
        rgb *= KromParticleLight(IN);
#endif
#endif
    rgb += emission;

    // Premultiplied: the image brings its color times its opacity already; the
    // opacity of particle, material and soft edge still act on the color.
    if (particleBlendMode == KROM_PARTICLE_BLEND_PREMULTIPLIED)
        rgb *= cover;
    return KromParticleOutput(IN, rgb, alpha);
}
