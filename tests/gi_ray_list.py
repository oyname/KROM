"""Check packed ray lists and indirect dimensions on Vulkan, including the tail group."""
import random
import struct
import subprocess
import tempfile
from pathlib import Path

from wgpu.utils.compute import compute_with_buffers

from gi_ray_queries import block


def compile_shader(text, height):
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "rank.hlsl"
        src.write_text(text)
        binary = src.with_suffix(".spv")
        subprocess.run(["dxc", "-spirv", "-T", "cs_6_0", "-E", "main",
                        "-DRC_TILE_X=8", f"-DRC_TILE_Y={height}", src, "-Fo", binary], check=True)
        subprocess.run(["spirv-val", binary], check=True)
        return binary.read_bytes()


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
    for height in (4, 8, 16):
        write, read = compile_shader(writer, height), compile_shader(reader, height)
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


def check_ranks():
    # Feed the production bucket insertion and rank shader the same candidates
    # in different orders, with permuted probe slots and different group sizes.
    shader = "radiance_cascades.hlsl"
    functions = block(shader, "// Until Trace,", "#endif\n#endif\n\n#if defined(RC_BATCH_BINS)") + "#endif\n"
    ranking = block(shader, "#elif defined(RC_RANK_LIST)\n", "#elif defined(RC_TRACE)\n").split("\n", 1)[1]
    count = 2049
    header = """
RWStructuredBuffer<uint> gBins : register(u0);
static const uint RC_NONE = ~0u;
static const uint RC_LIST_COUNT = 13u * 2049u;
static const uint RC_NEE_LIST = RC_LIST_COUNT + 1u + 32u;
static const uint RC_NEE_SAMPLES = 128u;
uint RcRecord(uint pixel) { return pixel * 12u; }
uint RcProbeSums(uint cascade, uint slot) { return RC_LIST_COUNT + 1u + slot * 8u; }
"""
    register = "#define RC_BUILD_LIST 1\n" + header + functions + """
StructuredBuffer<uint4> candidates : register(t1);
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gBins[RC_LIST_COUNT]) return;
    uint4 c = candidates[id.x];
    gBins[RC_LIST_COUNT - 1u - id.x] = c.x;
    if (c.z != 0u) RcRegisterSample(c.x, 0u, c.y, c.z);
    if (c.w != RC_NONE) RcRegisterSample(c.x, 1u, c.w, 2u);
}
"""
    none = 0xffffffff
    # All flag combinations, oversubscribed lights and mixed primary/secondary LODs.
    entries = [(p, p % 3, (p // 3) % 4, (p+1) % 3 if p % 5 == 0 else none) for p in range(count)]
    expected = [[none, 128, 128] for _ in entries]
    def key(item):
        pixel = item[0]
        return (((pixel * 0x9e3779b9) & none) >> 16) % 112, pixel

    for slot in range(3):
        rays = [(p, 0) for p, s, flags, _ in entries if slot == s and flags & 1]
        aims = [(p, 1) for p, s, flags, _ in entries if slot == s and flags & 2]
        aims += [(p, 2) for p, _, _, second in entries if second == slot]
        for samples in (rays, aims):
            for rank, (pixel, field) in enumerate(sorted(samples, key=key)):
                expected[pixel][field] = rank

    writer = compile_shader(register, 8)
    rng = random.Random(185)
    for height in (4, 8, 16):
        reader = compile_shader(header + functions + ranking, height)
        for slots in ((0, 1, 2), (2, 0, 1), (3, 1, 0)):
            rng.shuffle(entries)
            data = b"".join(struct.pack("<4I", p, slots[a], f, slots[b] if b != none else none)
                            for p, a, f, b in entries)
            scratch = bytearray((count*13+1+32+4*384)*4)
            struct.pack_into("<I", scratch, count*13*4, count)
            result = compute_with_buffers({0: scratch, 1: data}, {0: len(scratch)}, writer, n=(count+63)//64)
            width = 8*height
            out = compute_with_buffers({0: bytes(result[0])}, {0: len(scratch)}, reader, n=(count+width-1)//width)
            for pixel, ranks in enumerate(expected):
                assert struct.unpack_from("<3I", out[0], (12*pixel+4)*4) == tuple(ranks), (pixel, ranks)
        print("Stable ranks", width, "threads")


if __name__ == "__main__":
    check()
    check_ranks()
