#ifndef KROM_PER_OBJECT_BINDING_HLSL
#define KROM_PER_OBJECT_BINDING_HLSL

#include "krom_platform.hlsl"

#ifdef KROM_INSTANCED
struct KromPerObjectData
{
    float4x4 worldMatrix;
    float4x4 worldMatrixInvT;
    float4 entityId;
};

KROM_BUFFER_SRV(StructuredBuffer<KromPerObjectData>, g_kromPerObjects, 9);

#ifdef __spirv__
uint KromObjectIndex(uint instanceId)
{
    return instanceId;
}
#else
cbuffer KromInstanceDraw : register(b1)
{
    float4 g_kromInstanceDrawMeta;
};

uint KromObjectIndex(uint instanceId)
{
    return ((uint)g_kromInstanceDrawMeta.x) + instanceId;
}
#endif

float4 KromObjectPositionWS(float3 localPosition, uint instanceId)
{
    return mul(g_kromPerObjects[KromObjectIndex(instanceId)].worldMatrix, float4(localPosition, 1.0f));
}

float3 KromObjectNormalWS(float3 localNormal, uint instanceId)
{
    return mul((float3x3)g_kromPerObjects[KromObjectIndex(instanceId)].worldMatrixInvT, localNormal);
}

float3 KromObjectTangentWS(float3 localTangent, uint instanceId)
{
    return mul((float3x3)g_kromPerObjects[KromObjectIndex(instanceId)].worldMatrix, localTangent);
}

float4 KromObjectEntityId(uint instanceId)
{
    return g_kromPerObjects[KromObjectIndex(instanceId)].entityId;
}
#elif defined(KROM_VULKAN_PUSH_PER_OBJECT)
struct KromPerObjectPushConstantsData
{
    float4 worldRow0;
    float4 worldRow1;
    float4 worldRow2;
    float4 worldInvTRow0;
    float4 worldInvTRow1;
    float4 worldInvTRow2;
    float4 entityId;
};

[[vk::push_constant]]
KromPerObjectPushConstantsData g_kromPerObjectPush;

float4 KromObjectPositionWS(float3 localPosition)
{
    const float4 p = float4(localPosition, 1.0f);
    return float4(dot(g_kromPerObjectPush.worldRow0, p),
                  dot(g_kromPerObjectPush.worldRow1, p),
                  dot(g_kromPerObjectPush.worldRow2, p),
                  1.0f);
}

float3 KromObjectNormalWS(float3 localNormal)
{
    const float4 n = float4(localNormal, 0.0f);
    return float3(dot(g_kromPerObjectPush.worldInvTRow0, n),
                  dot(g_kromPerObjectPush.worldInvTRow1, n),
                  dot(g_kromPerObjectPush.worldInvTRow2, n));
}

float3 KromObjectTangentWS(float3 localTangent)
{
    const float4 t = float4(localTangent, 0.0f);
    return float3(dot(g_kromPerObjectPush.worldRow0, t),
                  dot(g_kromPerObjectPush.worldRow1, t),
                  dot(g_kromPerObjectPush.worldRow2, t));
}

float4 KromObjectEntityId()
{
    return g_kromPerObjectPush.entityId;
}
#else
cbuffer PerObject : register(b1)
{
    float4x4 worldMatrix;
    float4x4 worldMatrixInvT;
    float4 entityId;
};

float4 KromObjectPositionWS(float3 localPosition)
{
    return mul(worldMatrix, float4(localPosition, 1.0f));
}

float3 KromObjectNormalWS(float3 localNormal)
{
    return mul((float3x3)worldMatrixInvT, localNormal);
}

float3 KromObjectTangentWS(float3 localTangent)
{
    return mul((float3x3)worldMatrix, localTangent);
}

float4 KromObjectEntityId()
{
    return entityId;
}
#endif

// A reflection reverses the bitangent reconstructed from cross(N, T).
// Only the linear transform counts, never the packed instance parameters.
float KromTangentHandedness(float meshSign, float3x3 world)
{
    const float signUV = abs(meshSign) > 0.5f ? meshSign : 1.0f;
    return determinant(world) < 0.0f ? -signUV : signUV;
}

#ifdef KROM_INSTANCED
float KromObjectTangentSign(float meshSign, uint instanceId)
{
    return KromTangentHandedness(meshSign, (float3x3)g_kromPerObjects[KromObjectIndex(instanceId)].worldMatrix);
}
#else
float KromObjectTangentSign(float meshSign)
{
#ifdef KROM_VULKAN_PUSH_PER_OBJECT
    const float3x3 world = float3x3(g_kromPerObjectPush.worldRow0.xyz,
                                    g_kromPerObjectPush.worldRow1.xyz,
                                    g_kromPerObjectPush.worldRow2.xyz);
    return KromTangentHandedness(meshSign, world);
#else
    return KromTangentHandedness(meshSign, (float3x3)worldMatrix);
#endif
}
#endif

#ifdef KROM_INSTANCED
float3 KromScaledLocalPosition(float3 p, uint instanceId)
{
    const float sx = length(KromObjectTangentWS(float3(1, 0, 0), instanceId));
    const float sy = length(KromObjectTangentWS(float3(0, 1, 0), instanceId));
    const float sz = length(KromObjectTangentWS(float3(0, 0, 1), instanceId));
    return p * float3(sx, sy, sz);
}
#else
float3 KromScaledLocalPosition(float3 p)
{
    const float sx = length(KromObjectTangentWS(float3(1, 0, 0)));
    const float sy = length(KromObjectTangentWS(float3(0, 1, 0)));
    const float sz = length(KromObjectTangentWS(float3(0, 0, 1)));
    return p * float3(sx, sy, sz);
}
#endif

#endif
