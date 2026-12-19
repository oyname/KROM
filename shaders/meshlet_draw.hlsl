// One task group filters up to 32 meshlets of one opaque draw. Only the
// surviving local indices and the job/instance identifiers reach the mesh stage.
#define KROM_DRAW_MESHLETS 1
#include "meshlet_common.hlsl"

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

struct MeshPayload
{
    uint job;
    uint instance;
    uint local[32];
};

#ifdef KROM_DRAW_TASK
struct DrawParameters
{
    [[vk::offset(112)]] uint job;
    uint region;
};
[[vk::push_constant]] DrawParameters draw;
KROM_BUFFER_SRV(ByteAddressBuffer, drawArgs, 7);
groupshared MeshPayload result;
groupshared uint survivors;

[numthreads(32, 1, 1)]
void main(uint lane : SV_GroupIndex, uint3 group : SV_GroupID)
{
    const MeshletJob job = SelectDrawLod(gJobs[draw.job]);
    const uint record = RecordAddress(draw.region, job.itemIndex);
    if (lane == 0u)
    {
        survivors = 0u;
        result.job = draw.job;
        result.instance = drawArgs.Load(record + 16u);
    }
    GroupMemoryBarrierWithGroupSync();
    const uint local = group.x * 32u + lane;
    if (local < job.meshletCount && drawArgs.Load(record + 4u) != 0u)
    {
        const uint index = job.meshletFirst + local;
        if (MeshletVisible(job, gMeshlets[index], gBounds[index], draw.region != 0u))
        {
            uint slot;
            InterlockedAdd(survivors, 1u, slot);
            result.local[slot] = local;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    DispatchMesh(survivors, 1u, 1u, result);
}
#else
// Reuse exactly the instanced vertex transform and the fragment interface.
#define KROM_INSTANCED 1
#define main TransformVertex
#if defined(KROM_DRAW_PBR)
#include "pbr_lit.vs.hlsl"
#elif defined(KROM_DRAW_LIT)
#include "lit.vs.hlsl"
#else
#include "quad_unlit.vs.hlsl"
#endif
#undef main

KROM_BUFFER_SRV(ByteAddressBuffer, vertexData, 6);
[outputtopology("triangle")]
[numthreads(32, 1, 1)]
void main(uint lane : SV_GroupIndex, uint3 group : SV_GroupID, in payload MeshPayload data,
          out vertices VSOutput vertices[64], out indices uint3 triangles[124])
{
    const MeshletJob job = SelectDrawLod(gJobs[data.job]);
    const Meshlet m = gMeshlets[job.meshletFirst + data.local[group.x]];
    SetMeshOutputCounts(m.vertexCount, m.triangleCount);
    for (uint i = lane; i < m.vertexCount; i += 32u)
    {
        const uint ref = gMeshletVertices.Load((job.vertexFirst + m.vertexOffset + i) * 4u);
        // Mesh jobs have no compacted index range. Its fields hold UV offset and stride.
        const uint offset = ref * job.capacity;
        VSInput v;
        v.position = asfloat(vertexData.Load3(offset));
        v.normal = asfloat(vertexData.Load3(offset + 12u));
#ifndef KROM_DRAW_UNLIT
        v.tangent = asfloat(vertexData.Load4(offset + 24u));
#endif
        v.texCoord = asfloat(vertexData.Load2(offset + job.firstIndex));
        v.instanceId = data.instance;
        vertices[i] = TransformVertex(v);
    }
    for (uint t = lane; t < m.triangleCount; t += 32u)
    {
        const uint offset = job.triangleByteOffset + m.triangleOffset + t * 3u;
        triangles[t] = uint3(TriangleByte(offset), TriangleByte(offset + 1u), TriangleByte(offset + 2u));
    }
}
#endif
