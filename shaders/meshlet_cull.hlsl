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
#include "meshlet_common.hlsl"

RWByteAddressBuffer      gArgs     : register(u0);
RWByteAddressBuffer      gIndices  : register(u1);
// 0..3 instance culling (gpu_cull.hlsl); 4 meshlets tested, 5 meshlets culled,
// 6 triangles tested, 7 triangles drawn (phase 2 only: the set of the opaque pass)
RWStructuredBuffer<uint> gCounters : register(u2);

#if defined(KROM_MESHLET_DRAW_STATS)
// Only when requested. Reproduce the opaque task shader's visibility decisions
// from the same LOD, indirect records and Hi-Z. The compute jobs at the start
// of gJobs already counted themselves. No index expansion or extra draw.
[numthreads(KROM_MESHLET_GROUP, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    const uint drawIndex = group.y * 65535u + group.x;
    if (drawIndex >= (uint)gDepthSize.z)
        return;
    const MeshletJob job = SelectDrawLod(gJobs[gViewCounts.x + drawIndex]);
    if (gArgs.Load(RecordAddress(2u, job.itemIndex) + 4u) == 0u)
        return;

    uint4 counts = 0u;
    for (uint local = lane; local < job.meshletCount; local += KROM_MESHLET_GROUP)
    {
        const uint index = job.meshletFirst + local;
        const Meshlet m = gMeshlets[index];
        const bool visible = MeshletVisible(job, m, gBounds[index], true);
        counts += uint4(1u, visible ? 0u : 1u, m.triangleCount, visible ? m.triangleCount : 0u);
    }
    if (counts.x != 0u)
    {
        InterlockedAdd(gCounters[4], counts.x);
        InterlockedAdd(gCounters[5], counts.y);
        InterlockedAdd(gCounters[6], counts.z);
        InterlockedAdd(gCounters[7], counts.w);
    }
}
#endif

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

    const bool visible = MeshletVisible(job, m, b, MESHLET_REGION != 0u);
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
