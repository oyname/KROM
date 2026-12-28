"""Run production HLSL light selection and BVH4 leaf decoding on the GPU.

Requires dxc, spirv-val and wgpu-py. Run separately from FPS measurements.
"""
import itertools
from pathlib import Path
import struct
import subprocess
import tempfile

import wgpu
from wgpu.utils.compute import compute_with_buffers

SHADERS = Path(__file__).resolve().parents[1] / "shaders"

LEAVES = """
#define KROM_SCENE_BVH_NO_ALPHA_TEST 1
#include "scene_bvh_trace.hlsl"
RWStructuredBuffer<uint2> ranges : register(u0);
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint4 refs;
    uint hits = Bvh4HitOrder(gBlasNodes[id.x], id.x, false, float3(0,0,0),
                            float3(1,1,1), 0.0f, 10.0f, refs);
    uint entry = refs.x;
    BvhInstance inst = (BvhInstance)0;
    BVH4_READ_RANGE
    ranges[id.x] = hits == 1u ? uint2(first, count) : uint2(0, 0);
}
"""

LIGHTS = """
struct Lamp { float4 positionWS, directionWS, colorIntensity, params; };
static Lamp lights[4];
static uint lightCount;
static const uint scTlasNodeCount = 1u;
static bool gBvhIgnoreFrontFaces = false;
struct TraceStats { uint rays; };
float ScRandom(inout uint seed) { return (float(seed++) + 0.5f) / 64.0f; }
bool TraceAny(float3 p, float3 L, float tMin, float tMax, uint nodes, inout TraceStats stats)
{
    stats.rays += gBvhIgnoreFrontFaces ? 1u : 100u;
    return L.x < 0.0f;
}
#include "surface_cache_lighting.hlsl"
RWStructuredBuffer<uint4> results : register(u0);
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint mode = id.x / 128u;
    lightCount = mode == 0u ? 0u : (mode == 5u ? 4u : 1u);
    [unroll] for (uint i = 0u; i < 4u; ++i)
    {
        lights[i].positionWS = float4(i == 3u || mode == 4u ? -0.6f : 0.6f, 0.8f, 0, 1);
        lights[i].directionWS = float4(0, -1, 0, 0);
        lights[i].colorIntensity = float4(1, 0.5f, 0.25f, i + 1u);
        lights[i].params = float4(0.9f, 0.5f, 2, mode == 1u ? 0 : (mode == 3u ? 2 : 1));
    }
    uint seed = id.x % 64u;
    TraceStats stats = (TraceStats)0;
    float3 n = float3(0, id.x % 128u < 64u ? 1 : -1, 0);
    float3 e = ScLocalLightsSampled(float3(0,0,0), n, seed, stats);
    results[id.x] = uint4(asuint(e), seed + 256u * stats.rays);
}
"""


def compare(source, flag, inputs, size, groups):
    with tempfile.TemporaryDirectory() as folder:
        src = Path(folder) / "check.hlsl"
        src.write_text(source)
        binary = src.with_suffix(".spv")
        baseline = None
        for defines in ([], ["-D", flag + "=1"]):
            subprocess.run(["dxc", "-spirv", "-T", "cs_6_0", "-E", "main", "-I", SHADERS,
                            *defines, src, "-Fo", binary], check=True)
            subprocess.run(["spirv-val", binary], check=True)
            result = compute_with_buffers(inputs, {0: size}, binary.read_bytes(), n=groups)
            data = bytes(result[0])
            if baseline is not None and data != baseline:
                raise AssertionError(f"{flag} changed the GPU result")
            baseline = data
        return baseline


def check_leaves():
    nodes = bytearray()
    expected = bytearray()
    for slot, first, count in itertools.product(range(4), (0, 1, 2**26 - 1, 2**26, 2**27),
                                                 (1, 2, 4, 30, 31, 32, 63, 512)):
        children = [0xffffffff] * 4
        counts = [0] * 4
        children[slot], counts[slot] = first, count
        nodes.extend(struct.pack("<24f8I", *([1.] * 12 + [2.] * 12), *children, *counts))
        expected.extend(struct.pack("<2I", first, count))
    # Platform binding 64 + the BLAS buffer's t1 slot.
    actual = compare(LEAVES, "KROM_OPT_BVH_ACCESS", {65: nodes}, len(expected), len(nodes) // 128)
    if actual != expected:
        raise AssertionError("incorrect triangle range or fallback")
    print(f"BVH4: {len(expected) // 8} leaf ranges matched")


def check_lights():
    data = compare(LIGHTS, "KROM_OPT_GI_TRACE", {}, 768 * 16, 12)
    for i, (r, g, b, state) in enumerate(struct.iter_unpack("<3fI", data)):
        mode = i // 128
        contributes = mode >= 2 and i % 128 < 64
        if state != i % 64 + (257 if contributes else 0):
            raise AssertionError(f"ray count or seed changed at {i}")
        if mode != 5 and (r > 0) != (contributes and mode != 4):
            raise AssertionError(f"incorrect light visibility at {i}")
    print("GI: 768 light samples, shadow counts and random states matched")


if __name__ == "__main__":
    print(wgpu.utils.get_default_device().adapter.info)
    check_leaves()
    check_lights()
