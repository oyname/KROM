// Meshlet culling of the opaque items GPU occlusion culls (addons/forward/GpuOcclusion.cpp),
// the second stage after the instance test of gpu_cull.hlsl. One kernel per KROM_MESHLET_* define:
//
//   KROM_MESHLET_INIT    per job: index counts of the job's three argument records to 0,
//                        firstIndex to the job's range; clears the meshlet counters
//   KROM_MESHLET_PHASE1  per meshlet of all jobs: frustum and cone test for the depth
//                        prepass of phase 1 -> index buffer A, record of region 0
//   KROM_MESHLET_PHASE2  per meshlet of all jobs: frustum, cone and Hi-Z against the
//                        pyramid of the phase 1 depth -> index buffer B, record of region 2
//   KROM_MESHLET_FINISH1 per job: a count of region 0 past the job's range becomes 0
//   KROM_MESHLET_FINISH2 per job: the same for region 2; the late prepass (region 1)
//                        draws the same indices as the opaque pass (region 2)
//
// One dispatch covers the meshlets of every job: thread t belongs to the last job with
// firstThread <= t (binary search over the jobs). The meshlet data of all submeshes
// lives in one pool (GpuResourceRuntime::MeshletPoolBuffers), a job names its part.
// A job is an opaque item with one instance whose submesh has meshlets. Its argument
// records are those of the instance culling (RecordAddress, 20 bytes each): this code
// only writes their index count and first index, the instance count stays the one the
// instance test wrote. A job whose instance is not drawn in a phase (instance count 0)
// skips its meshlets there. The indices written are submesh vertex indices, so the
// vertex buffer and vertex shader stay as they are. A and B have the same layout: the
// job's range [firstIndex, firstIndex + capacity) holds at most all its triangles.
//
// Conventions as meshoptimizer (assets/MeshletTypes.hpp): a meshlet faces away when
// dot(normalize(apex - camera), axis) >= cutoff; cutoff 1 means never cull by the cone.
// CPU reference: MeshletCullCpu (addons/forward/MeshletCull.cpp).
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

cbuffer MeshletView : register(b3)
{
    float4x4  gViewProj;      // FrameConstants::viewProjMatrix
    float4    gPlanes[6];     // normalized, inside: dot(xyz, p) + w >= 0
    float4    gCameraPos;     // xyz
    uint4     gViewCounts;    // x jobs, y items (records per region), z flags, w threads
    float4    gDepthSize;     // xy depth size of the pyramid
    HiZLayout gLayout;        // pyramid of the phase 1 depth
};

#define MESHLET_VIEW_STATS 1u
#define MESHLET_VIEW_NO_HIZ 2u
#define MESHLET_JOB_CONE 1u

KROM_BUFFER_SRV(StructuredBuffer<Meshlet>, gMeshlets, 10);
KROM_BUFFER_SRV(StructuredBuffer<MeshletBounds>, gBounds, 11);
KROM_BUFFER_SRV(ByteAddressBuffer, gMeshletVertices, 12);
KROM_BUFFER_SRV(ByteAddressBuffer, gMeshletTriangles, 13);
KROM_BUFFER_SRV(StructuredBuffer<float2>, gPyramid, 14);
KROM_BUFFER_SRV(StructuredBuffer<MeshletJob>, gJobs, 15);

RWByteAddressBuffer      gArgs     : register(u0);
RWByteAddressBuffer      gIndices  : register(u1);
// 0..3 instance culling (gpu_cull.hlsl); 4 meshlets tested, 5 meshlets culled,
// 6 triangles tested, 7 triangles drawn (phase 2 only: the set of the opaque pass)
RWStructuredBuffer<uint> gCounters : register(u2);

uint RecordAddress(uint region, uint item)
{
    return (region * gViewCounts.y + item) * 20u;
}

#if defined(KROM_MESHLET_INIT)
[numthreads(KROM_MESHLET_GROUP, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x < 4u)
        gCounters[4u + id.x] = 0u;
    if (id.x >= gViewCounts.x)
        return;
    const MeshletJob job = gJobs[id.x];
    [unroll]
    for (uint region = 0u; region < 3u; ++region)
    {
        const uint a = RecordAddress(region, job.itemIndex);
        gArgs.Store(a, 0u);
        gArgs.Store(a + 8u, job.firstIndex);
        gArgs.Store(a + 12u, 0u);
    }
}
#endif

#if defined(KROM_MESHLET_FINISH1) || defined(KROM_MESHLET_FINISH2)
// A count past the job's range means meshlet data that does not match the job
// (the range holds all its triangles): part of it was never written, so the
// record draws nothing rather than indices of another job or old ones. After
// phase 2 the late prepass gets the record of the opaque pass.
[numthreads(KROM_MESHLET_GROUP, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gViewCounts.x)
        return;
    const MeshletJob job = gJobs[id.x];
#if defined(KROM_MESHLET_FINISH1)
    const uint a0 = RecordAddress(0u, job.itemIndex);
    const uint count0 = gArgs.Load(a0);
    gArgs.Store(a0, count0 > job.capacity ? 0u : count0);
#else
    const uint a2 = RecordAddress(2u, job.itemIndex);
    const uint sum = gArgs.Load(a2);
    const uint count = sum > job.capacity ? 0u : sum;
    gArgs.Store(a2, count);
    gArgs.Store(RecordAddress(1u, job.itemIndex), count);
#endif
}
#endif

#if defined(KROM_MESHLET_PHASE1) || defined(KROM_MESHLET_PHASE2)

#if defined(KROM_MESHLET_PHASE1)
#define MESHLET_REGION 0u
#else
#define MESHLET_REGION 2u
#endif

uint TriangleByte(uint offset)   // byte in the pool
{
    return (gMeshletTriangles.Load(offset & ~3u) >> ((offset & 3u) * 8u)) & 0xFFu;
}

// The job of a thread: the last one with firstThread <= thread (ascending).
uint FindJob(uint thread)
{
    uint lo = 0u;
    uint hi = gViewCounts.x - 1u;
    while (lo < hi)
    {
        const uint mid = (lo + hi + 1u) >> 1u;
        if (gJobs[mid].firstThread <= thread)
            lo = mid;
        else
            hi = mid - 1u;
    }
    return lo;
}

[numthreads(KROM_MESHLET_GROUP, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gViewCounts.w || gViewCounts.x == 0u)
        return;
    const MeshletJob job = gJobs[FindJob(id.x)];
    const uint local = id.x - job.firstThread;
    if (local >= job.meshletCount)
        return;
    const uint record = RecordAddress(MESHLET_REGION, job.itemIndex);
    if (gArgs.Load(record + 4u) == 0u)
        return;   // the instance is not drawn in this phase
    const Meshlet m = gMeshlets[job.meshletFirst + local];
    const MeshletBounds b = gBounds[job.meshletFirst + local];
#if defined(KROM_MESHLET_PHASE2)
    const bool stats = (gViewCounts.z & MESHLET_VIEW_STATS) != 0u;
    if (stats)
    {
        InterlockedAdd(gCounters[4], 1u);
        InterlockedAdd(gCounters[6], m.triangleCount);
    }
#endif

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
#if defined(KROM_MESHLET_PHASE2)
    if (visible && (gViewCounts.z & MESHLET_VIEW_NO_HIZ) == 0u)
        visible = BoxVisible(center, float3(radius, radius, radius), gViewProj, gLayout, gPyramid, gDepthSize.xy);
#endif
    if (!visible)
    {
#if defined(KROM_MESHLET_PHASE2)
        if (stats)
            InterlockedAdd(gCounters[5], 1u);
#endif
        return;
    }

    const uint count = m.triangleCount * 3u;
    uint base;
    gArgs.InterlockedAdd(record, count, base);
    // The range holds every triangle of the job; a sum past it (meshlet data that
    // does not match the job) writes nothing beyond it.
    if (base + count > job.capacity)
        return;
    const uint first = job.firstIndex + base;
    for (uint t = 0u; t < m.triangleCount; ++t)
    {
        [unroll]
        for (uint k = 0u; k < 3u; ++k)
        {
            const uint corner = TriangleByte(job.triangleByteOffset + m.triangleOffset + t * 3u + k);
            const uint vertex = gMeshletVertices.Load((job.vertexFirst + m.vertexOffset + corner) * 4u);
            gIndices.Store((first + t * 3u + k) * 4u, vertex);
        }
    }
#if defined(KROM_MESHLET_PHASE2)
    if (stats)
        InterlockedAdd(gCounters[7], m.triangleCount);
#endif
}
#endif
