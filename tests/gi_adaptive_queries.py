"""Vulkan regression tests for RC rate selection and closest-hit vertex reuse."""
import struct

import wgpu

from gi_ray_queries import block, measure
from gi_shader_variants import compare


def check_rate():
    shader = "radiance_cascades.hlsl"
    source = block(shader, "float4 RcBytes(uint word)", "// The rays and the aimed samples") + """
RWStructuredBuffer<uint4> results : register(u0);
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x;
    const uint RC_RECEIVER = 0, RC_NONE = 0xffffffffu;
    uint old = i == 1 ? RC_NONE : 0;
    uint coverage = i == 2 ? 95 : i == 3 ? 128 : 96;
    float rcDecay = i == 4 ? 0.82f : i == 5 ? 0.0f : 0.95f;
    uint rcGuideRays = i == 6 ? 1 : 0, rcRayDivisor = 2, rcRayCap = i == 7 ? 64 : 0;
    float3 n = float3(0, i == 8 ? 0.94f : 1.0f, 0);
    float3 norm = n * 127.0f + 128.0f;
    float4 pos = float4(64, 64, 64, 53);
    uint gLast[2], gState[32];
    gLast[0] = RcPackBytes(pos + float4(i == 9 ? 2 : i == 10 ? 8 : 0, 0, 0, i == 11 ? 1 : 0));
    gLast[1] = RcPackBytes(float4(norm + float3(i == 12 ? 3 : 0, 0, 0), i == 13 ? 22 : 23));
""" + block(shader, "    float age = 0.0f;", "    gWork[info + 2u] = skip;") + """
    results[i] = uint4(gState[2*i], gState[2*i+1], 0, skip);
}
"""
    # Masks 0, 1, 3 rotate over one, two or four frames.
    reference = [1, 0, 1, 3, 1, 0, 0, 0, 1, 1, 0, 1, 1, 1]
    measure("RC_STABLE", source, {}, list(zip(reference, [3] + reference[1:])))


def check_closest():
    source = """
#define KROM_SCENE_BVH_NO_ALPHA_TEST 1
#define RC_TRACE 1
#include "scene_bvh_trace.hlsl"
RWStructuredBuffer<uint4> results : register(u0);
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    TraceStats stats = TraceStatsZero();
    TraceHit h;
    float3 o = float3(float(id.x % 16) / 16.0f, float(id.x / 16) / 16.0f, 0);
    bool found = TraceClosest(o, float3(0,0,1), 0, 100, 1, h, stats);
    results[id.x*2] = uint4(asuint(h.normalWS), found ? h.triangleIndex : 0xffffffffu);
    results[id.x*2+1] = uint4(asuint(h.t), asuint(h.u), asuint(h.v), h.instance);
}
"""
    def node(count):
        return struct.pack("<24f8I", *([0.]*12 + [2.]*12), 0, *([0xffffffff]*3), count, 0, 0, 0)

    # The far triangle wins only outside the two smaller overlapping triangles.
    # The latter have opposite winding at equal distance.
    tris = struct.pack("<36f", 0,0,2,0, 1,0,2,0, 0,1,2,0,
                       0,0,1,0, .5,0,1,0, 0,.5,1,0,
                       0,0,1,0, 0,.5,1,0, .5,0,1,0)
    inst = struct.pack("<24f16I", *([1,0,0,0, 0,1,0,0, 0,0,1,0]*2), *([0]*16))
    data = compare(source, "KROM_OPT_BVH_TRIANGLE", {64: node(1), 65: node(3), 66: tris, 67: inst},
                   256 * 32, 256)
    for i, (_, _, nz, index, t, _, _, _) in enumerate(struct.iter_unpack("<3fI3fI", data)):
        radius = i % 16 + i // 16
        expected = (2, -1, 1) if radius <= 8 else (0, 1, 2) if radius <= 16 else (0xffffffff, 0, 0)
        if (index, nz, t) != expected:
            raise AssertionError((i, index, nz, t))
    print("BVH_TRIANGLE 256 hits and misses matched including equal-distance ties")


if __name__ == "__main__":
    print(wgpu.utils.get_default_device().adapter.info)
    check_rate()
    check_closest()
