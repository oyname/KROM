// =============================================================================
// KROM Engine - shaders/scene_bvh_skin.hlsl
// Moves the skinned meshes of the scene BVH into this frame's pose, before
// anything traces it. Two kernels (collision/SkinnedBvh.hpp has the CPU
// reference, addons/scene_bvh/SkinnedBvhPass.cpp dispatches them):
//   KROM_BVH_SKIN   one group per job: up to 64 triangles from their bind pose
//   KROM_BVH_REFIT  one thread per wide node: its child boxes from the triangles
//                   (leaf) or the child node (inner). Dispatched level by level,
//                   deepest first, with a UAV barrier in between.
// =============================================================================
#include "krom_platform.hlsl"

cbuffer BvhSkinDispatch : register(b3)
{
    uint gFirst;   // job of group 0 (skin) or thread 0 (refit)
    uint gCount;   // jobs of this dispatch
    uint2 gPad;
};

// Layouts: collision/WideBvh.hpp, MeshBvh.hpp, SkinnedBvh.hpp.
struct Bvh4Node
{
    float4 minX;
    float4 minY;
    float4 minZ;
    float4 maxX;
    float4 maxY;
    float4 maxZ;
    uint4  child;
    uint4  count;
};

struct BvhTriangle
{
    float3 v0;
    uint   primitive;
    float3 v1;
    uint   pad1;
    float3 v2;
    uint   pad2;
};

RWStructuredBuffer<BvhTriangle> gTriangles : register(u0);

#ifdef KROM_BVH_SKIN

struct SkinVertex
{
    float3 position;
    uint   pad;
    uint4  bones;
    float4 weights;
};

struct SkinTriangle
{
    uint3 vertices;
    uint  primitive;
};

struct BoneMatrix
{
    float4 rows[3];
};

struct SkinJob
{
    uint firstTarget;
    uint firstTriangle;
    uint count;
    uint firstVertex;
    uint firstBone;
    uint boneCount;
    uint2 pad;
};

KROM_BUFFER_SRV(StructuredBuffer<SkinVertex>,   gVertices,      0);
KROM_BUFFER_SRV(StructuredBuffer<SkinTriangle>, gSkinTriangles, 1);
KROM_BUFFER_SRV(StructuredBuffer<BoneMatrix>,   gBones,         2);
KROM_BUFFER_SRV(StructuredBuffer<SkinJob>,      gJobs,          3);

float3 BonePoint(uint bone, float3 p)
{
    const BoneMatrix m = gBones[bone];
    return float3(dot(m.rows[0].xyz, p) + m.rows[0].w,
                  dot(m.rows[1].xyz, p) + m.rows[1].w,
                  dot(m.rows[2].xyz, p) + m.rows[2].w);
}

// As SkinPosition in the skinned vertex shaders: a bone outside the palette
// leaves the vertex in its bind pose.
float3 SkinnedPosition(SkinJob job, uint vertex)
{
    const SkinVertex v = gVertices[job.firstVertex + vertex];
    if (any(v.bones >= uint4(job.boneCount, job.boneCount, job.boneCount, job.boneCount)))
        return v.position;
    return BonePoint(job.firstBone + v.bones.x, v.position) * v.weights.x +
           BonePoint(job.firstBone + v.bones.y, v.position) * v.weights.y +
           BonePoint(job.firstBone + v.bones.z, v.position) * v.weights.z +
           BonePoint(job.firstBone + v.bones.w, v.position) * v.weights.w;
}

[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint index : SV_GroupIndex)
{
    if (group.x >= gCount)
        return;
    const SkinJob job = gJobs[gFirst + group.x];
    if (index >= job.count)
        return;
    const SkinTriangle t = gSkinTriangles[job.firstTriangle + index];
    BvhTriangle result;
    result.v0 = SkinnedPosition(job, t.vertices.x);
    result.primitive = t.primitive;
    result.v1 = SkinnedPosition(job, t.vertices.y);
    result.pad1 = 0u;
    result.v2 = SkinnedPosition(job, t.vertices.z);
    result.pad2 = 0u;
    gTriangles[job.firstTarget + index] = result;
}

#endif

#ifdef KROM_BVH_REFIT

struct RefitJob
{
    uint node;
    uint nodeOffset;
    uint triangleOffset;
    uint pad;
};

KROM_BUFFER_SRV(StructuredBuffer<RefitJob>, gJobs, 3);
RWStructuredBuffer<Bvh4Node> gNodes : register(u1);

static const uint BVH4_EMPTY_CHILD = 0xFFFFFFFFu;

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gCount)
        return;
    const RefitJob job = gJobs[gFirst + id.x];
    Bvh4Node node = gNodes[job.node];
    float3 lo[4];
    float3 hi[4];
    [loop] for (uint i = 0u; i < 4u; ++i)
    {
        const uint child = node.child[i];
        const uint count = node.count[i];
        float3 bmin = float3(1e30f, 1e30f, 1e30f);
        float3 bmax = float3(-1e30f, -1e30f, -1e30f);
        if (child == BVH4_EMPTY_CHILD)
        {
            bmin = float3(0.0f, 0.0f, 0.0f);
            bmax = float3(0.0f, 0.0f, 0.0f);
        }
        else if (count == 0u)
        {
            const Bvh4Node n = gNodes[job.nodeOffset + child];
            [unroll] for (uint c = 0u; c < 4u; ++c)
                if (n.child[c] != BVH4_EMPTY_CHILD)
                {
                    bmin = min(bmin, float3(n.minX[c], n.minY[c], n.minZ[c]));
                    bmax = max(bmax, float3(n.maxX[c], n.maxY[c], n.maxZ[c]));
                }
        }
        else
        {
            [loop] for (uint k = 0u; k < count; ++k)
            {
                const BvhTriangle t = gTriangles[job.triangleOffset + child + k];
                bmin = min(bmin, min(t.v0, min(t.v1, t.v2)));
                bmax = max(bmax, max(t.v0, max(t.v1, t.v2)));
            }
        }
        lo[i] = bmin;
        hi[i] = bmax;
    }
    node.minX = float4(lo[0].x, lo[1].x, lo[2].x, lo[3].x);
    node.minY = float4(lo[0].y, lo[1].y, lo[2].y, lo[3].y);
    node.minZ = float4(lo[0].z, lo[1].z, lo[2].z, lo[3].z);
    node.maxX = float4(hi[0].x, hi[1].x, hi[2].x, hi[3].x);
    node.maxY = float4(hi[0].y, hi[1].y, hi[2].y, hi[3].y);
    node.maxZ = float4(hi[0].z, hi[1].z, hi[2].z, hi[3].z);
    gNodes[job.node] = node;
}

#endif
