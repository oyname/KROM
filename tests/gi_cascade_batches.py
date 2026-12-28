"""Check packed cascade dispatches on Vulkan with DXC, spirv-val and wgpu-py."""
import struct
import subprocess
import tempfile
from pathlib import Path

from wgpu.utils.compute import compute_with_buffers

from gi_ray_queries import block


def check():
    # Keep the real shader's pool sizes, workgroup selection and indirect writer.
    shader = "radiance_cascades.hlsl"
    sizes = block(shader, "static const uint RC_CASCADES", "static const uint RC_NONE")
    bins = block(shader, "uint RcDirectionBits(", "uint2 RcDirectionTexel(")
    mapping = block(shader, "#if defined(RC_BATCH_BINS) && (defined(RC_CLEAR_BINS)", "#if defined(RC_CLEAR)\n")
    writer = block(shader, "RWByteAddressBuffer gArgs", "#elif defined(RC_CLEAR_BINS)")
    common = sizes + bins + """
#define RC_BATCH_BINS
#define RC_ARGS
#define RC_CLEAR_BINS
StructuredBuffer<uint> gWork : register(t1);
""" + mapping
    lookup = """
RWStructuredBuffer<uint2> results : register(u0);
StructuredBuffer<uint> indices : register(t2);
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint local = indices[id.x];
    uint c = RcBinCascade(local);
    bool valid = RcBinSlot(local, c) < min(gWork[c], RC_POOL[c]);
    results[id.x] = valid ? uint2(c, RC_BIN_BASE[c] + local) : uint2(~0u, ~0u);
}
"""
    with tempfile.TemporaryDirectory() as tmp:
        def compile_shader(body):
            src = Path(tmp) / "check.hlsl"
            src.write_text(common + body)
            binary = src.with_suffix(".spv")
            subprocess.run(["dxc", "-spirv", "-T", "cs_6_0", "-E", "main", src, "-Fo", binary], check=True)
            subprocess.run(["spirv-val", binary], check=True)
            return binary.read_bytes()

        args = compile_shader(writer.replace("register(u3)", "register(u0)"))
        locate = compile_shader(lookup)
        pools = (4096, 2048, 512, 128)
        for counts in [(0, 0, 0, 0), (0, 0, 0, 1), (1, 0, 2, 0), (51, 30, 12, 3),
                       pools, (4097, 3000, 600, 129)]:
            work = struct.pack("<4I", *counts)
            active = [min(n, cap) * (128 << (2*i)) for i, (n, cap) in enumerate(zip(counts, pools))]
            params = compute_with_buffers({1: work}, {0: 9*12}, args, n=1)
            records = list(struct.iter_unpack("<3I", bytes(params[0])))
            assert records[0] == (sum(active)//64, 1, 1) and records[0][0] <= 65535
            assert records[4:8] == [(n//128, 1, 1) for n in active]
            assert records[8] == (min(counts[0], pools[0]), 1, 1)
            # Check both sides of each group boundary, including the excess
            # invocations when DispatchIndirect is unavailable.
            indices, expected = [], []
            base = start = 0
            for c, n in enumerate(active):
                for i in sorted({0, 1, 63, 64, n//2, n-65, n-64, n-1}):
                    if 0 <= i < n:
                        indices.append(start+i)
                        expected.append((c, base+i))
                base += pools[c] * (128 << (2*c))
                start += n
            indices.extend([start, max(base-1, start+1)])
            expected.extend([(0xffffffff, 0xffffffff)]*2)
            query = struct.pack(f"<{len(indices)}I", *indices)
            actual = compute_with_buffers({1: work, 2: query}, {0: len(indices)*8}, locate, n=len(indices))
            assert list(struct.iter_unpack("<2I", bytes(actual[0]))) == expected, counts
            print("Passed", counts)


if __name__ == "__main__":
    check()
