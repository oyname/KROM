"""Compare the production serial and parallel class selection on Vulkan."""
import random
import struct
import subprocess
import tempfile
from pathlib import Path

from wgpu.utils.compute import compute_with_buffers

from gi_ray_queries import block


def check():
    rng = random.Random(185)
    histograms = [[0] * 256]
    for top in (0, 3, 4, 39, 40, 41, 128, 255):
        for count in (1, 63, 64, 65, 4096):
            bins = [0] * 256
            bins[top] = count
            for delta in (1, 40, 41):
                if top >= delta:
                    bins[top-delta] = 1
            histograms.append(bins)
    for _ in range(256):
        bins = [0] * 256
        for _ in range(rng.randrange(1, 512)):
            bins[rng.randrange(256)] += 1
        histograms.append(bins)

    shader = "radiance_cascades.hlsl"
    kernel = block(shader, "#ifdef RC_PARALLEL_SELECT", "    // Key refinement")
    # Use one group per test case. The production shader dispatches a single group.
    kernel = kernel.replace("uint3 id : SV_DispatchThreadID",
                            "uint3 id : SV_GroupThreadID, uint3 group : SV_GroupID")
    src = """
#define rcCascade 0u
#define RC_EMITTER_HISTOGRAM (group.x * 262u)
#define RC_EMITTER_CUT (RC_EMITTER_HISTOGRAM + 256u)
#define RC_EMITTER_PARTIAL (RC_EMITTER_CUT + 1u)
#define RC_EMITTER_REMAIN (RC_EMITTER_CUT + 2u)
#define RC_EMITTER_KEY_FINE (RC_EMITTER_CUT + 3u)
#define RC_EMITTER_KEY_INDEX (RC_EMITTER_CUT + 4u)
#define RC_EMITTER_KEY_LIMIT (RC_EMITTER_CUT + 5u)
RWStructuredBuffer<uint> gWork : register(u0);
""" + block(shader, "static const uint RC_MAX_EMITTERS", "static const uint RC_EMITTER_WORDS") + kernel + "}\n"
    data = b"".join(struct.pack("<262I", *bins, *([0]*6)) for bins in histograms)
    results = []
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "select.hlsl"
        binary = path.with_suffix(".spv")
        path.write_text(src)
        for flags in ([], ["-DRC_PARALLEL_SELECT"]):
            subprocess.run(["dxc", "-spirv", "-T", "cs_6_0", "-E", "main", *flags, path, "-Fo", binary], check=True)
            subprocess.run(["spirv-val", binary], check=True)
            out = compute_with_buffers({0: data}, {0: len(data)}, binary.read_bytes(), n=len(histograms))
            results.append(bytes(out[0]))
    assert results[0] != data
    assert results[0] == results[1]
    print(len(histograms), "histograms matched")


def check_weights():
    # Probe every list length and both ends of the sample interval. The
    # zero-emission first light exercises the zero-total fallback too.
    shader = "radiance_cascades.hlsl"
    source = """
struct RcEmitter { float3 centre, emission; float area; };
static const uint RC_MAX_EMITTERS = 64;
RcEmitter RcLoadEmitter(uint i)
{
    RcEmitter e;
    e.centre = float3(i % 5, i % 11, i % 17);
    e.emission = float3(i % 3, i % 7, i % 5);
    e.area = 0.005f * (i + 1);
    return e;
}
""" + block(shader, "float RcEmitterPower(", "// Bound each weight") + """
RWStructuredBuffer<uint2> output : register(u0);
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint emitters = 1u + id.x % 64u;
    float3 ao = float3(id.x % 5u, id.x % 17u, id.x % 7u);
    float4 aim = (id.x / 64u) / 255.0f;
    uint chosen;
    float chance;
""" + block(shader, "#ifdef RC_LOW_STORAGE", "            }\n            const RcEmitter em = RcLoadEmitter(chosen);") + """
    output[id.x] = uint2(chosen, asuint(chance));
}
"""
    results = []
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "weights.hlsl"
        binary = path.with_suffix(".spv")
        path.write_text(source)
        for flags in ([], ["-DRC_LOW_STORAGE"]):
            subprocess.run(["dxc", "-spirv", "-T", "cs_6_0", "-E", "main", *flags, path, "-Fo", binary], check=True)
            subprocess.run(["spirv-val", binary], check=True)
            out = compute_with_buffers({}, {0: 64*256*8}, binary.read_bytes(), n=256)
            results.append(list(struct.iter_unpack("<If", out[0])))
    # Arithmetic can round differently when the intermediate array disappears.
    for original, recomputed in zip(*results):
        assert original[0] == recomputed[0]
        assert abs(original[1] - recomputed[1]) <= 1e-6
    print(len(results[0]), "emitter choices matched")


if __name__ == "__main__":
    check()
    check_weights()
