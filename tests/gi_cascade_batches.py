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
    uint c;
    bool valid = RcResolveBatchBin(local, c);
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

        index32 = block(shader, "uint RcBinIndex32(", "#endif")
        rows = compile_shader(index32 + """
RWStructuredBuffer<uint> results : register(u0);
[numthreads(32,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    results[id.y * 96u + id.x] = RcBinIndex32(id.xy);
}
""")
        result = compute_with_buffers({}, {0: 192*4}, rows, n=(3, 2, 1))
        assert struct.unpack("<192I", bytes(result[0])) == tuple(
            group*64 + row*32 + lane for row in range(2) for group in range(3) for lane in range(32))

        variants = {}
        for width in (32, 64, 128, 256):
            for batch in (False, True):
                flags = f"#define RC_BIN_THREADS {width}\n"
                if not batch:
                    flags += "#undef RC_BATCH_BINS\n"
                variants[width, batch] = compile_shader(flags + writer.replace("register(u3)", "register(u0)"))
        locate = compile_shader(lookup)
        pools = (4096, 2048, 512, 128)
        # Every pattern of empty ranges, including coincident prefix ends.
        cases = [tuple((mask >> c) & 1 for c in range(4)) for mask in range(16)]
        cases += [(1, 0, 2, 0), (51, 30, 12, 3), pools, (4097, 3000, 600, 129),
                  (0xffffffff,) * 4]
        for counts in cases:
            work = struct.pack("<4I", *counts)
            active = [min(n, cap) * (128 << (2*i)) for i, (n, cap) in enumerate(zip(counts, pools))]
            for (width, batch), args in variants.items():
                params = compute_with_buffers({1: work}, {0: 9*12}, args, n=1)
                records = list(struct.iter_unpack("<3I", bytes(params[0])))
                for i, count in enumerate([sum(active)] if batch else active):
                    x, y, z = records[i]
                    assert x <= 65535 and z == 1 and y == (2 if width == 32 else 1)
                    assert count <= x*y*width < count + width
                assert records[4:8] == [(n//128, 1, 1) for n in active]
                assert records[8] == (min(counts[0], pools[0]), 1, 1)
            # Check both sides of each group boundary, including the excess
            # invocations when DispatchIndirect is unavailable.
            indices, expected = [], []
            base = start = 0
            for c, n in enumerate(active):
                # Exhaust small cases and both sides of the largest group
                # at each boundary, including the 128-bin half group.
                for i in sorted({*range(min(n, 256)), n//2, *range(max(0, n-256), n)}):
                    if 0 <= i < n:
                        indices.append(start+i)
                        expected.append((c, base+i))
                base += pools[c] * (128 << (2*c))
                start += n
            excess = [*range(start, start+256), max(base-1, start+256)]
            indices.extend(excess)
            expected.extend([(0xffffffff, 0xffffffff)] * len(excess))
            query = struct.pack(f"<{len(indices)}I", *indices)
            actual = compute_with_buffers({1: work, 2: query}, {0: len(indices)*8}, locate, n=len(indices))
            assert list(struct.iter_unpack("<2I", bytes(actual[0]))) == expected, counts
            print("Passed", counts)


if __name__ == "__main__":
    check()
