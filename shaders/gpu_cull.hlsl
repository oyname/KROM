// GPU occlusion culling of the opaque instances of one view, in two phases
// (addons/forward/GpuOcclusion.cpp). One kernel per KROM_CULL_* define:
//
//   KROM_CULL_INIT    per item:     clears the three argument records and counters
//   KROM_CULL_UPDATE  per instance of the previous frame: visibility of what it
//                     drew, tested against its final pyramid and matrices
//   KROM_CULL_PHASE1  per instance: instances visible last frame -> compacted1
//   KROM_CULL_PHASE2  per instance: the rest against the pyramid of the phase 1
//                     depth -> compacted2
//   KROM_CULL_MERGE   per instance: appends compacted2 behind compacted1, writes
//                     the record of the opaque pass (phase 1 + phase 2)
//
// Argument records (DrawIndexedIndirectArgs, 20 bytes) in gArgs: region 0 phase 1,
// region 1 phase 2, region 2 both; record of item i at (region * itemCount + i) * 20.
// The compacted instances of an item stay in its own range [first, first + count)
// of the per-object buffer, so the vertex shaders read them unchanged (Vulkan:
// gl_InstanceIndex includes firstInstance; DX11: the per-draw base constant is
// the item's first instance and SV_InstanceID counts from 0).
#include "krom_platform.hlsl"
#include "hiz_common.hlsl"
#include "gpu_cull_box.hlsl"   // BoxVisible

#define KROM_CULL_GROUP 64

struct CullInstance
{
    float3 center;
    uint   slot;        // stable slot of the instance (visibility of the last frame)
    float3 extents;
    uint   itemFlags;   // item index << 2 | 2 = new slot (no visibility yet) | 1 = never occluded
    uint   srcIndex;    // index in the per-object buffer of the frame
    uint   pad0;        // scalars, not uint3: std430 would align a uint3 to 16 bytes
    uint   pad1;
    uint   pad2;
};

struct CullItem
{
    uint firstInstance;
    uint instanceCount;
    uint indexCount;
    uint pad;
};

struct PerObjectCull { float4 v[9]; };   // PerObjectConstants, 144 bytes

cbuffer CullParams : register(b3)
{
    float4x4  gViewProj;    // FrameConstants::viewProjMatrix of this frame
    float4x4  gPrevViewProj;
    uint4     gCounts;      // x instances, y items, z previous instances, w flags
    float4    gDepthSize;   // xy depth size of this frame, zw of the previous frame
    HiZLayout gLayout;      // pyramid of the phase 1 depth
    HiZLayout gPrevLayout;  // final pyramid of the previous frame
};

#define CULL_FLAG_PREV_PYRAMID 1u
#define CULL_FLAG_FREEZE       2u
#define CULL_FLAG_RESET        4u

KROM_BUFFER_SRV(StructuredBuffer<CullInstance>, gInstances, 10);
KROM_BUFFER_SRV(StructuredBuffer<CullItem>, gItems, 11);
KROM_BUFFER_SRV(StructuredBuffer<PerObjectCull>, gPerObject, 12);
KROM_BUFFER_SRV(StructuredBuffer<CullInstance>, gPrevInstances, 13);
KROM_BUFFER_SRV(StructuredBuffer<float2>, gPyramid, 14);
KROM_BUFFER_SRV(StructuredBuffer<float2>, gPrevPyramid, 15);
KROM_BUFFER_SRV(StructuredBuffer<uint>, gPrevState, 9);

RWByteAddressBuffer               gArgs       : register(u0);
RWStructuredBuffer<PerObjectCull> gCompacted1 : register(u1);
RWStructuredBuffer<PerObjectCull> gCompacted2 : register(u2);
RWStructuredBuffer<uint>          gVisibility : register(u3);
RWStructuredBuffer<uint>          gState      : register(u4);   // 0 culled, 1 phase 1, 2 phase 2
RWStructuredBuffer<uint>          gCounters   : register(u5);   // candidates, phase 1, phase 2, occluded

uint RecordAddress(uint region, uint item)
{
    return (region * gCounts.y + item) * 20u;
}

#if defined(KROM_CULL_INIT)
[numthreads(KROM_CULL_GROUP, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    // Also clear the four meshlet counters for task-only views, which
    // have no indexed meshlet jobs and never run KROM_MESHLET_INIT.
    if (id.x < 8u)
        gCounters[id.x] = 0u;
    if (id.x >= gCounts.y)
        return;
    const CullItem item = gItems[id.x];
    [unroll]
    for (uint region = 0u; region < 3u; ++region)
    {
        const uint a = RecordAddress(region, id.x);
        gArgs.Store4(a, uint4(item.indexCount, 0u, 0u, 0u));
        gArgs.Store(a + 16u, item.firstInstance);
    }
}
#endif

#if defined(KROM_CULL_UPDATE)
[numthreads(KROM_CULL_GROUP, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gCounts.z)
        return;
    const CullInstance inst = gPrevInstances[id.x];
    bool visible = gPrevState[id.x] != 0u;
    if (visible && (gCounts.w & CULL_FLAG_PREV_PYRAMID) != 0u && (inst.itemFlags & 1u) == 0u)
        visible = BoxVisible(inst.center, inst.extents, gPrevViewProj, gPrevLayout, gPrevPyramid, gDepthSize.zw);
    gVisibility[inst.slot] = visible ? 1u : 0u;
}
#endif

#if defined(KROM_CULL_PHASE1)
[numthreads(KROM_CULL_GROUP, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gCounts.x)
        return;
    const CullInstance inst = gInstances[id.x];
    const uint itemIndex = inst.itemFlags >> 2u;
    const bool always = (inst.itemFlags & 1u) != 0u;
    const bool lastVisible = (gCounts.w & CULL_FLAG_RESET) == 0u && (inst.itemFlags & 2u) == 0u &&
                             gVisibility[inst.slot] != 0u;
    InterlockedAdd(gCounters[0], 1u);
    if (!always && !lastVisible)
    {
        gState[id.x] = 0u;
        return;
    }
    const CullItem item = gItems[itemIndex];
    uint local;
    gArgs.InterlockedAdd(RecordAddress(0u, itemIndex) + 4u, 1u, local);
    gCompacted1[item.firstInstance + local] = gPerObject[inst.srcIndex];
    gState[id.x] = 1u;
    InterlockedAdd(gCounters[1], 1u);
}
#endif

#if defined(KROM_CULL_PHASE2)
[numthreads(KROM_CULL_GROUP, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gCounts.x || gState[id.x] != 0u)
        return;
    const CullInstance inst = gInstances[id.x];
    // Frozen: the kept set stays as it is; an instance new since then is drawn
    // and joins the set (no update runs while frozen).
    const bool frozen = (gCounts.w & CULL_FLAG_FREEZE) != 0u;
    if (frozen && (inst.itemFlags & 2u) != 0u)
        gVisibility[inst.slot] = 1u;
    else if (frozen || !BoxVisible(inst.center, inst.extents, gViewProj, gLayout, gPyramid, gDepthSize.xy))
    {
        InterlockedAdd(gCounters[3], 1u);
        return;
    }
    const uint itemIndex = inst.itemFlags >> 2u;
    const CullItem item = gItems[itemIndex];
    uint local;
    gArgs.InterlockedAdd(RecordAddress(1u, itemIndex) + 4u, 1u, local);
    gCompacted2[item.firstInstance + local] = gPerObject[inst.srcIndex];
    gState[id.x] = 2u;
    InterlockedAdd(gCounters[2], 1u);
}
#endif

#if defined(KROM_CULL_MERGE)
[numthreads(KROM_CULL_GROUP, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gCounts.x)
        return;
    const CullInstance inst = gInstances[id.x];
    const uint itemIndex = inst.itemFlags >> 2u;
    const CullItem item = gItems[itemIndex];
    const uint local = inst.srcIndex - item.firstInstance;
    const uint n1 = gArgs.Load(RecordAddress(0u, itemIndex) + 4u);
    const uint n2 = gArgs.Load(RecordAddress(1u, itemIndex) + 4u);
    if (local < n2)
        gCompacted1[item.firstInstance + n1 + local] = gCompacted2[item.firstInstance + local];
    if (local == 0u)
        gArgs.Store(RecordAddress(2u, itemIndex) + 4u, n1 + n2);
}
#endif
