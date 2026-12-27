"""GPU contract test for the production WebGPU lighting kernels. Requires wgpu-py."""
from pathlib import Path
import struct
import subprocess
import tempfile

import wgpu

ROOT = Path(__file__).resolve().parents[1]


def generate(folder):
    script = folder / 'variants.cmake'
    script.write_text(f'''include("{ROOT.as_posix()}/cmake/KromWebLighting.cmake")
foreach(v IN ITEMS A B C D)
    krom_web_lighting("{ROOT.as_posix()}/shaders/web_lighting.wgsl" "${{v}}.wgsl" "${{v}}")
endforeach()
''')
    subprocess.run(['cmake', '-P', str(script)], cwd=folder, check=True)


def run(device, source):
    # The first blocker is farther away than the second. Verify both interval
    # queries and closest-hit queries, including an empty interval and a miss.
    source += """
@compute @workgroup_size(1)
fn intervalTest() {
    let o = vec3f(0,0,0);
    let d = vec3f(0,0,1);
    tests[0] = vec4f(sceneHit(o,d,.001,8,true).distance,
                     sceneHit(o,d,.001,8,false).distance,
                     sceneHit(o,d,.001,1,true).distance,
                     sceneHit(o,-d,.001,8,true).distance);
}
"""
    module = device.create_shader_module(code=source)
    usage = wgpu.BufferUsage

    def storage(data):
        return device.create_buffer_with_data(data=data, usage=usage.STORAGE | usage.COPY_SRC)

    def node(count):
        return struct.pack('<3fI3fI', -4,-4,0,0, 4,4,5,count)

    def triangle(z):
        return struct.pack('<12f', -3,-3,z,0, 3,-3,z,0, 0,3,z,0)

    identity = (1,0,0,0, 0,1,0,0, 0,0,1,0)
    # Exercise both sides of the 64-triangle split and the 4096 stride.
    sizes = [1,12,64,65,4097]
    total = sum(sizes)
    instances, materials = bytearray(), bytearray()
    start = links = 0
    for i, size in enumerate(sizes):
        instances += struct.pack('<24f12I', *identity, *identity, 0,0,i,0, *([0]*8))
        taps = min(64, max(1,4096//size))
        materials += struct.pack('<8f4I', 1,.5,.25,1, 0,0,0,0, start,size,taps,links)
        links += size*taps
        start += size

    frame = bytearray(2048)
    struct.pack_into('<4f', frame, 384+4*16, .75,.5,.25,0)
    texture = device.create_texture(size=(1,1,6), format='rgba8unorm', usage=wgpu.TextureUsage.TEXTURE_BINDING)
    buffers = {
        0: device.create_buffer_with_data(data=frame, usage=usage.UNIFORM),
        13: texture.create_view(dimension='cube'), 15: device.create_sampler(),
        17: storage(node(1)), 18: storage(instances), 19: storage(node(2)),
        20: storage(triangle(4)+triangle(1)+triangle(2)*max(sizes)),
        21: storage(materials), 28: storage(bytes(total*32)), 29: storage(bytes(16)),
        30: storage(bytes(total*32)), 31: storage(bytes(links*4)),
    }

    def dispatch(entry, slots, x=1, y=1):
        pipeline = device.create_compute_pipeline(layout='auto', compute=dict(module=module, entry_point=entry))
        bindings = [dict(binding=i,resource=buffers[i] if i in (13,15) else dict(buffer=buffers[i])) for i in slots]
        group = device.create_bind_group(layout=pipeline.get_bind_group_layout(0), entries=bindings)
        encoder = device.create_command_encoder()
        compute = encoder.begin_compute_pass()
        compute.set_pipeline(pipeline)
        compute.set_bind_group(0, group)
        compute.dispatch_workgroups(x,y)
        compute.end()
        device.queue.submit([encoder.finish()])

    dispatch('intervalTest',[17,18,19,20,29])
    blocked, closest, limit, miss = struct.unpack('<4f',device.queue.read_buffer(buffers[29]))
    assert blocked < 8 and (closest,limit,miss)==(1,1,8)
    dispatch('updateSurfaces',[0,13,15,17,18,19,20,21,28,31],len(sizes),64)
    results = [bytes(device.queue.read_buffer(buffers[31]))]
    for step in range(6):
        if step:
            buffers[28],buffers[30] = buffers[30],buffers[28]
            dispatch('propagateLight',[21,28,30,31],len(sizes),64)
        data = bytes(device.queue.read_buffer(buffers[28]))
        assert all(row[3]==row[7]==1 for row in struct.iter_unpack('<8f',data))
        results.append(data)
    return results


if __name__ == '__main__':
    adapter = wgpu.gpu.request_adapter_sync(power_preference='high-performance')
    print(adapter.info)
    device = adapter.request_device_sync()
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        generate(folder)
        for variant in 'ABCD':
            result = run(device,(folder/f'{variant}.wgsl').read_text())
            if variant=='A':
                reference = result
            assert result == reference, variant
            print(variant, 'shadow intervals, links and six cache stages OK')
