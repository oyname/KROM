#include "krom_platform.hlsl"
#include "hiz_common.hlsl"
#include "gpu_cull_box.hlsl"   // BoxVisible

#define KROM_MESHLET_GROUP 64

struct Meshlet
{
    uint vertexOffset;     // in the vertex references
    uint triangleOffset;   // in the triangle bytes
    uint vertexCount;
    uint triangleCount;
};

struct MeshletBounds       // 48 bytes, scalars: std430 would align a float3 to 16 bytes
{
    float centerX, centerY, centerZ, radius;
    float apexX, apexY, apexZ, coneCutoff;
    float axisX, axisY, axisZ, pad;
};

struct MeshletJob          // 128 bytes, MeshletCullJob (addons/forward/MeshletCull.hpp)
{
    uint   itemIndex;          // record of the item in each region
    uint   firstIndex;         // range in index buffer A and B
    uint   capacity;           // indices of the range (all triangles * 3)
    uint   meshletCount;
    uint   firstThread;        // meshlets of the jobs before
    uint   meshletFirst;       // in gMeshlets / gBounds
    uint   vertexFirst;        // uint in gMeshletVertices
    uint   triangleByteOffset; // byte in gMeshletTriangles
    uint4  flags;              // x: MESHLET_JOB_CONE
    float4 world0;             // rows of the world matrix
    float4 world1;
    float4 world2;
    float4 cameraLocal;        // object space: camera (w 1) or ray direction (w 0)
    float4 scale;              // x bound of the largest stretch of the world matrix
};

// Every group of a draw, including all depth passes, makes the same
// decision. flags.yzw address the coarser level in the same pool.
MeshletJob SelectDrawLod(MeshletJob job)
{
    if (job.scale.y > 0.0f && job.scale.z <= job.scale.w)
    {
        job.meshletCount = uint(job.scale.y);
        job.meshletFirst = job.flags.y;
        job.vertexFirst = job.flags.z;
        job.triangleByteOffset = job.flags.w;
    }
    return job;
}

cbuffer MeshletView : register(b3)
{
    float4x4  gViewProj;      // FrameConstants::viewProjMatrix
    float4    gPlanes[6];     // normalized, inside: dot(xyz, p) + w >= 0
    float4    gCameraPos;     // xyz
    uint4     gViewCounts;    // x jobs, y items (records per region), z flags, w threads
    float4    gDepthSize;     // xy depth size of the pyramid, z task jobs for statistics
    HiZLayout gLayout;        // pyramid of the phase 1 depth
};

#define MESHLET_VIEW_STATS 1u
#define MESHLET_VIEW_NO_HIZ 2u
#define MESHLET_JOB_CONE 1u

#ifdef KROM_DRAW_MESHLETS
KROM_BUFFER_SRV(StructuredBuffer<Meshlet>, gMeshlets, 0);
KROM_BUFFER_SRV(StructuredBuffer<MeshletBounds>, gBounds, 1);
KROM_BUFFER_SRV(ByteAddressBuffer, gMeshletVertices, 2);
KROM_BUFFER_SRV(ByteAddressBuffer, gMeshletTriangles, 3);
KROM_BUFFER_SRV(StructuredBuffer<float2>, gPyramid, 4);
KROM_BUFFER_SRV(StructuredBuffer<MeshletJob>, gJobs, 5);

#else
KROM_BUFFER_SRV(StructuredBuffer<Meshlet>, gMeshlets, 10);
KROM_BUFFER_SRV(StructuredBuffer<MeshletBounds>, gBounds, 11);
KROM_BUFFER_SRV(ByteAddressBuffer, gMeshletVertices, 12);
KROM_BUFFER_SRV(ByteAddressBuffer, gMeshletTriangles, 13);
KROM_BUFFER_SRV(StructuredBuffer<float2>, gPyramid, 14);
KROM_BUFFER_SRV(StructuredBuffer<MeshletJob>, gJobs, 15);

#endif

uint RecordAddress(uint region, uint item)
{
    return (region * gViewCounts.y + item) * 20u;
}

uint TriangleByte(uint offset)   // byte in the pool
{
    return (gMeshletTriangles.Load(offset & ~3u) >> ((offset & 3u) * 8u)) & 0xFFu;
}

bool MeshletVisible(MeshletJob job, Meshlet m, MeshletBounds b, bool testDepth)
{
    const float4 localCenter = float4(b.centerX, b.centerY, b.centerZ, 1.0f);
    const float3 center = float3(dot(job.world0, localCenter), dot(job.world1, localCenter),
                                 dot(job.world2, localCenter));
    const float radius = b.radius * job.scale.x;
    bool visible = m.triangleCount > 0u;
    [unroll]
    for (uint p = 0u; p < 6u; ++p)
        visible = visible && dot(gPlanes[p].xyz, center) + gPlanes[p].w >= -radius;
    if (visible && (job.flags.x & MESHLET_JOB_CONE) != 0u && b.coneCutoff < 1.0f)
    {
        // In object space: whether a face points away from the camera does not change
        // with the world matrix (non-uniform scale, shear), the cone stays a cone.
        const float3 apex = float3(b.apexX, b.apexY, b.apexZ);
        const float3 axis = float3(b.axisX, b.axisY, b.axisZ);
        const float3 view = job.cameraLocal.w > 0.5f ? apex - job.cameraLocal.xyz : job.cameraLocal.xyz;
        const float axisLength = length(axis);
        const float viewLength = length(view);
        if (axisLength > 1e-8f && viewLength > 1e-8f &&
            dot(view / viewLength, axis / axisLength) >= b.coneCutoff)
            visible = false;
    }
    if (testDepth && visible && (gViewCounts.z & MESHLET_VIEW_NO_HIZ) == 0u)
        visible = BoxVisible(center, float3(radius, radius, radius), gViewProj, gLayout, gPyramid, gDepthSize.xy);
    return visible;
}
