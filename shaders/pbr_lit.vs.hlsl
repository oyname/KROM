// KROM_MESH_VARIANT_PBR
// KROM_PBR_INSTANCE_PARAMS
// KROM_POSITION_ONLY_DEPTH
// =============================================================================
// KROM Engine — shaders/pbr_lit.vs.hlsl
// Vertex Shader: PBR-Lit (HLSL)
// Targets: DX11 (DXBC), DX12 (DXIL), Vulkan (SPIR-V via DXC -spirv)
// =============================================================================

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
    float4       featureParams[9]; // add-on parameter blocks (FrameConstants::featureParams)
};

#include "per_object_binding.hlsl"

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
};

struct VSInput
{
    VK_LOC(0) float3 position : POSITION;
    VK_LOC(1) float3 normal   : NORMAL;
    VK_LOC(2) float4 tangent  : TANGENT;
    VK_LOC(4) float2 texCoord : TEXCOORD0;
#ifdef KROM_INSTANCED
    uint instanceId : SV_InstanceID;
#endif
};

// The depth prepass and the main pass use different variants of this shader and the main
// pass compares depths for equality: both positions need SPIR-V's Invariant (18).
// Only on an output of the entry point, never on a member of VSOutput: unoptimized
// SPIR-V keeps local copies of that struct, where the decoration is invalid.
#ifdef __spirv__
#define KROM_INVARIANT [[vk::ext_decorate(18)]]
#else
#define KROM_INVARIANT
#endif

// Everything but the position, which has to come first in the interface.
struct VSOutput
{
    float3 positionWS     : TEXCOORD1;
    float3 normalWS       : TEXCOORD2;
    float4 tangentWS      : TEXCOORD3;
    float2 texCoord       : TEXCOORD0;
    float3 scaledLocalPosition : TEXCOORD4;
    float2 meshUV : TEXCOORD5;
    // Object origin in world space, constant per draw (meshlet debug colour).
    nointerpolation float3 objectOriginWS : TEXCOORD6;
#ifdef KROM_INSTANCED
    nointerpolation float3 instanceTint : TEXCOORD7;
#endif
};

float3 SafeNormalizeVS(float3 v)
{
    float len2 = dot(v, v);
    return (len2 > 1e-12f) ? (v * rsqrt(len2)) : float3(1.0f, 0.0f, 0.0f);
}

// The opaque depth pass must use exactly the same position arithmetic.
#if defined(KROM_DEPTH_PREPASS) && !defined(KROM_ALPHA_TEST) && defined(KROM_MOTION_VECTORS) && defined(KROM_INSTANCED)
// TAA motion written by the prepass (ForwardTaa.cpp, PrepareTaaPrepassMotion):
// the camera of this and the last frame without the sub-pixel offset, and the
// last world matrix of each per-object entry. entityId.y holds the entry's index
// + 1 in the frame's per-object list, which GPU culling's compaction keeps.
cbuffer KromMotionParams : register(b3)
{
    float4x4 kromMotionCurrentViewProj;
    float4x4 kromMotionPreviousViewProj;
    float4   kromMotionParams;
};
KROM_BUFFER_SRV(StructuredBuffer<float4x4>, g_kromPreviousWorld, 8);

struct KromMotionOutput
{
    float4 clipNow  : TEXCOORD0;
    float4 clipLast : TEXCOORD1;
};

void main(VSInput IN, KROM_INVARIANT out float4 positionCS : SV_POSITION, out KromMotionOutput OUT)
{
    float4 posWS = KromObjectPositionWS(IN.position, IN.instanceId);
    positionCS = mul(viewProjMatrix, posWS);
    const uint source = (uint)g_kromPerObjects[KromObjectIndex(IN.instanceId)].entityId.y;
    float4 lastWS = posWS;
    if (source != 0u)
        lastWS = mul(g_kromPreviousWorld[source - 1u], float4(IN.position, 1.0f));
    OUT.clipNow = mul(kromMotionCurrentViewProj, posWS);
    OUT.clipLast = mul(kromMotionPreviousViewProj, lastWS);
}
#elif defined(KROM_DEPTH_PREPASS) && !defined(KROM_ALPHA_TEST)
void main(VSInput IN, KROM_INVARIANT out float4 positionCS : SV_POSITION)
{
#ifdef KROM_INSTANCED
    float4 posWS = KromObjectPositionWS(IN.position, IN.instanceId);
#else
    float4 posWS = KromObjectPositionWS(IN.position);
#endif
    positionCS = mul(viewProjMatrix, posWS);
}
#else
void main(VSInput IN, KROM_INVARIANT out float4 positionCS : SV_POSITION, out VSOutput OUT)
{
#ifdef KROM_INSTANCED
    const uint objectIndex = IN.instanceId;
    const float tangentSign = KromObjectTangentSign(IN.tangent.w, objectIndex);
    float4 posWS   = KromObjectPositionWS(IN.position, objectIndex);
    float3 N = SafeNormalizeVS(KromObjectNormalWS(IN.normal, objectIndex));
    float3 T = SafeNormalizeVS(KromObjectTangentWS(IN.tangent.xyz, objectIndex));
#else
    const float tangentSign = KromObjectTangentSign(IN.tangent.w);
    float4 posWS   = KromObjectPositionWS(IN.position);
    float3 N = SafeNormalizeVS(KromObjectNormalWS(IN.normal));
    float3 T = SafeNormalizeVS(KromObjectTangentWS(IN.tangent.xyz));
#endif
    T = SafeNormalizeVS(T - N * dot(N, T));
    positionCS          = mul(viewProjMatrix, posWS);
    OUT.positionWS      = posWS.xyz;
    OUT.normalWS        = N;
    OUT.tangentWS       = float4(T, tangentSign);
    float2 scale = uvScale;
    float2 offset = uvOffset;
#ifdef KROM_INSTANCED
    // See PbrInstanceBinding::Pack. The normal transform uses only the 3x3.
    const KromPerObjectData data = g_kromPerObjects[KromObjectIndex(objectIndex)];
    const bool varied = data.entityId.w == 1.0f;
    if (varied)
    {
        scale = data.worldMatrixInvT._m03_m13;
        offset = data.worldMatrixInvT._m23_m33;
    }
    OUT.instanceTint = varied ? data.worldMatrixInvT[3].xyz : baseColorFactor.rgb;
#endif
    OUT.texCoord        = IN.texCoord * scale + offset;
    OUT.meshUV          = IN.texCoord;
#ifdef KROM_INSTANCED
    OUT.objectOriginWS  = KromObjectPositionWS(float3(0.0f, 0.0f, 0.0f), objectIndex).xyz;
#else
    OUT.objectOriginWS  = KromObjectPositionWS(float3(0.0f, 0.0f, 0.0f)).xyz;
#endif
#ifdef KROM_INSTANCED
    OUT.scaledLocalPosition = boxTileSize > 0.0f ? KromScaledLocalPosition(IN.position, IN.instanceId) : 0.0f;
#else
    OUT.scaledLocalPosition = boxTileSize > 0.0f ? KromScaledLocalPosition(IN.position) : 0.0f;
#endif
}
#endif
