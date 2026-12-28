"""Measure exact query savings on controlled GPU inputs. Requires DXC, spirv-val and wgpu."""
from pathlib import Path
import struct
import subprocess
import tempfile

import wgpu
from wgpu.utils.compute import compute_with_buffers

SHADERS = Path(__file__).resolve().parents[1] / "shaders"


def block(shader, start, end):
    # Exercise the actual sample loops with deterministic inputs and query counters.
    text = (SHADERS / shader).read_text()
    i = text.index(start)
    return text[i:text.index(end, i)]


def measure(name, source, inputs, counts):
    totals = []
    baseline = None
    with tempfile.TemporaryDirectory() as folder:
        src = Path(folder) / "check.hlsl"
        src.write_text(source)
        binary = src.with_suffix(".spv")
        for enabled in (False, True):
            flags = ["-D", "KROM_OPT_" + name + "=1"] if enabled else []
            subprocess.run(["dxc", "-spirv", "-T", "cs_6_0", "-E", "main", "-I", SHADERS,
                            *flags, src, "-Fo", binary], check=True)
            subprocess.run(["spirv-val", binary], check=True)
            results = compute_with_buffers(inputs, {0: len(counts)*16}, binary.read_bytes(), n=len(counts))
            rows = list(struct.iter_unpack("<4I", bytes(results[0])))
            rgb = [row[:3] for row in rows]
            if enabled and rgb != baseline:
                raise AssertionError(f"{name} changed results")
            baseline = rgb
            actual = [row[3] for row in rows]
            if actual != [pair[int(enabled)] for pair in counts]:
                raise AssertionError(f"{name} unexpected counters {actual}")
            totals.append(sum(actual))
    print(name, len(counts), "matched, counters", totals)
    return baseline


def check_direct():
    source = """
RWStructuredBuffer<uint4> output : register(u0);
float3 ScSunIrradiance(float3 p, float3 n, inout uint calls) { ++calls; return p * n; }
float3 ScLocalLightsAll(float3 p, float3 n, inout uint calls) { return p + n; }
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint stats = 0u;
    float3 sum = 0.0f;
    const float3 n = float3(1, 0, 0);
    uint points = id.x < 16u ? 4u : 2u;
""" + block("surface_cache_update.hlsl", "#ifdef KROM_OPT_REUSE_DIRECT", "        [loop] for (uint k") + """
    [loop] for (uint k = 0u; k < points; ++k)
    {
        bool blocked = (id.x & (1u << k)) != 0u;
        float3 at = blocked ? float3(0, 1, 2) : float3(k+1, 3, 4);
""" + block("surface_cache_update.hlsl", "#ifdef KROM_OPT_REUSE_DIRECT\n            // Only", "        const float3 now = sum") + """
    output[id.x] = uint4(asuint(sum), stats);
}
"""
    measure("REUSE_DIRECT", source, {}, [(n, n-max(0, i.bit_count()-1)) for n in (4, 2) for i in range(1 << n)])


def check_sun():
    source = """
#define KROM_SCENE_BVH_NO_ALPHA_TEST 1
#define SC_KERNEL_RESOLVE 1
#include "scene_bvh_trace.hlsl"
struct Lamp { float4 positionWS, directionWS, colorIntensity, params; };
static Lamp lights[1];
static const uint lightCount = 1u;
static const uint scTlasNodeCount = 1u;
float ScRandom(inout uint seed) { return 0.5f; }
#include "surface_cache_lighting.hlsl"
RWStructuredBuffer<uint4> output : register(u0);
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    TraceStats stats = TraceStatsZero();
    lights[0].positionWS = float4(0,0,-1,0);
    lights[0].colorIntensity = 1.0f;
    lights[0].params = 0.0f;
    uint mask = 0u;
    [loop] for (uint i = 0u; i < 4u; ++i)
    {
        float x = (id.x & (1u << i)) != 0u ? 0.2f : 0.95f;
        float3 e = ScSunIrradiance(float3(x,0.2f,0), float3(0,0,1), stats);
        if (e.x > 0) mask |= 1u << i;
    }
    output[id.x] = uint4(mask, stats.overflows, 0u, stats.nodesVisited);
}
"""
    node = struct.pack("<24f8I", *([0.]*12 + [1.]*12), 0, *([0xffffffff]*3), 1, 0, 0, 0)
    tri = struct.pack("<12f", 0,0,1,0, 1,0,1,0, 0,1,1,0)
    instance = struct.pack("<24f16I", *([1,0,0,0, 0,1,0,0, 0,0,1,0]*2), *([0]*16))
    masks = measure("SUN_BLOCKER", source, {64: node, 65: node, 66: tri, 67: instance},
                    [(8, 8-2*max(0, i.bit_count()-1)) for i in range(16)])
    if masks != [(15-i, 0, 0) for i in range(16)]:
        raise AssertionError("incorrect visibility or stack overflow")


def check_sky():
    source = """
RWStructuredBuffer<uint4> output : register(u0);
static float remainingWeight;
static float3 light;
static bool occluded;
static const uint scTlasNodeCount = 1u;
static const float SC_PI = 3.14159265f;
static const float SC_MAX_RADIANCE = 40.0f;
bool TraceAny(float3 p, float3 d, float a, float b, uint nodes, inout uint stats)
{ ++stats; return occluded; }
float3 ScLocalProbeIrradiance(float3 p, float3 n, out float weight)
{ weight = remainingWeight; return 0.25f; }
float3 ScGlobalIrradiance(float3 n) { return light; }
float3 ScFarFieldIrradiance(float3 p, float3 n, bool visible)
{ return 0.25f + (visible ? light : 0.0f) * remainingWeight; }
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    float scRayLength = (id.x & 1u) ? 3.0f : 0.0f;
    float tMax = scRayLength;
    remainingWeight = (id.x & 2u) ? 0.0f : ((id.x & 16u) ? 0.0001f : 1.0f);
    light = (id.x & 4u) ? float3(1,0,0) : 0.0f;
    occluded = (id.x & 8u) != 0u;
    float3 o = 0.0f, dir = float3(0,0,1), radiance;
    uint stats = 0u;
""" + block("surface_cache_gather.hlsl", "#ifdef KROM_OPT_SKIP_SKY", "    }\n    // Bounded like Lumen") + """
    output[id.x] = uint4(asuint(radiance), stats);
}
"""
    measure("SKIP_SKY", source, {}, [(i & 1, int((i & 7) == 5)) for i in range(32)])


if __name__ == "__main__":
    print(wgpu.utils.get_default_device().adapter.info)
    check_direct()
    check_sun()
    check_sky()
