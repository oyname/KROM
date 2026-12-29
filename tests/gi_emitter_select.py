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
RWStructuredBuffer<uint> gSelection : register(u0);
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


if __name__ == "__main__":
    check()
