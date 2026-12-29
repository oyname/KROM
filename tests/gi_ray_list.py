"""Check packed ray lists and indirect dimensions on Vulkan, including the tail group."""
import struct
import subprocess
import tempfile
from pathlib import Path

from wgpu.utils.compute import compute_with_buffers

from gi_ray_queries import block


def check():
    shader = "radiance_cascades.hlsl"
    append = block(shader, "    // Preserve aimed-only texels", "#else")
    consume = block(shader, "    const uint index = group.x * (RC_TILE_X", "#endif")
    # Keep a guard word at either end of the scratch range, replace the
    # surface lookup with an explicit mask and count visits to each pixel.
    header = """
static const uint2 rcSize = uint2(37, 19);
static const uint RC_LIST_COUNT = 704;
static const uint RC_LIST_ARGS = 108;
RWStructuredBuffer<uint> gBins : register(u0);
RWByteAddressBuffer gArgs : register(u1);
StructuredBuffer<uint> mask : register(t2);
[numthreads(RC_TILE_X, RC_TILE_Y, 1)]
void main(uint3 id : SV_DispatchThreadID, uint lane : SV_GroupIndex, uint3 group : SV_GroupID)
{
"""
    writer = header + """
    if (any(id.xy >= rcSize) || !mask[id.y * rcSize.x + id.x]) return;
""" + append + "}\n"
    reader = header + consume + """
    InterlockedAdd(gBins[706u + id.y * rcSize.x + id.x], 1u);
}
"""
    with tempfile.TemporaryDirectory() as tmp:
        def compile_shader(text):
            src = Path(tmp) / "list.hlsl"
            src.write_text(text)
            binary = src.with_suffix(".spv")
            subprocess.run(["dxc", "-spirv", "-T", "cs_6_0", "-E", "main",
                            "-DRC_TILE_X=8", f"-DRC_TILE_Y={height}", src, "-Fo", binary], check=True)
            subprocess.run(["spirv-val", binary], check=True)
            return binary.read_bytes()

        for height in (4, 8, 16):
            write, read = compile_shader(writer), compile_shader(reader)
            for active in (0, 1, 31, 32, 33, 63, 64, 65, 127, 128, 129, 703):
                mask = [int((i * 13) % 703 < active) for i in range(703)]
                words = [0] * (706 + 703)
                words[0] = words[705] = 12345
                buffers = {0: struct.pack("<1409I", *words), 1: struct.pack("<108xIII", 0, 1, 1),
                           2: struct.pack("<703I", *mask)}
                result = compute_with_buffers(buffers, {0: 1409*4, 1: 120}, write, n=(5, (19+height-1)//height, 1))
                args = struct.unpack_from("<III", result[1], 108)
                assert args == ((active+8*height-1)//(8*height), 1, 1)
                data = bytes(result[0])
                words = struct.unpack("<1409I", data)
                assert words[0] == words[705] == 12345 and words[704] == active
                if active:
                    values = compute_with_buffers({0: data}, {0: len(data)}, read, n=args)
                    assert list(struct.unpack("<1409I", values[0])[706:]) == mask
            print("Passed", 8*height, "threads")


if __name__ == "__main__":
    check()
