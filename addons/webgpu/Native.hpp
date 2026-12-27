#pragma once
#include "Context.hpp"
#include "renderer/IDevice.hpp"
#include <algorithm>
#include <type_traits>
#include <span>
#include <unordered_map>
#include <vector>

namespace kromgpu
{
// Private interop for WGSL pipelines with auto layouts. The frame executor
// owns Begin/End/Submit, including for passes recorded through this encoder.
wgpu::CommandEncoder &NativeEncoder(engine::renderer::ICommandList &);
wgpu::TextureView NativeView(engine::renderer::IDevice &, engine::TextureHandle);
engine::TextureHandle RegisterView(engine::renderer::IDevice &, const wgpu::TextureView &);
engine::BufferHandle RegisterBuffer(engine::renderer::IDevice &, const wgpu::Buffer &);

class BindGroups
{
    // Auto layouts are exclusive to a pipeline. Hold strong references so
    // neither a pipeline nor a resource address can be recycled under a key.
    struct Value
    {
        wgpu::RenderPipeline render;
        wgpu::ComputePipeline compute;
        std::vector<wgpu::BindGroupEntry> entries;
        wgpu::BindGroup group;
    };
    std::unordered_map<size_t, Value> cache;
public:
    void Clear() { cache.clear(); }

    template<class P>
    wgpu::BindGroup Find(const P &pipeline, std::span<const wgpu::BindGroupEntry> entries)
    {
        size_t key = reinterpret_cast<size_t>(pipeline.Get());
        auto mix = [&](uint64_t x) { key ^= std::hash<uint64_t>{}(x) + 0x9e3779b9 + (key<<6) + (key>>2); };
        for (auto &e : entries)
        {
            mix(e.binding);
            mix(reinterpret_cast<size_t>(e.buffer.Get()));
            mix(e.offset);
            mix(e.size);
            mix(reinterpret_cast<size_t>(e.textureView.Get()));
            mix(reinterpret_cast<size_t>(e.sampler.Get()));
        }
        if (cache.size() >= 512 && !cache.contains(key)) Clear();
        auto &v = cache[key];
        auto same = [](auto &a, auto &b) {
            return a.binding == b.binding && a.buffer.Get() == b.buffer.Get() &&
                a.offset == b.offset && a.size == b.size &&
                a.textureView.Get() == b.textureView.Get() && a.sampler.Get() == b.sampler.Get();
        };
        auto &owner = [&]() -> P& {
            if constexpr (std::is_same_v<P,wgpu::RenderPipeline>) return v.render;
            else return v.compute;
        }();
        if (owner.Get() == pipeline.Get() &&
            std::equal(entries.begin(), entries.end(), v.entries.begin(), v.entries.end(), same))
            return v.group;
        v = {};
        owner = pipeline;
        v.entries.assign(entries.begin(), entries.end());
        wgpu::BindGroupDescriptor desc{};
        desc.layout = pipeline.GetBindGroupLayout(0);
        desc.entryCount = entries.size();
        desc.entries = entries.data();
        return v.group = Get().device.CreateBindGroup(&desc);
    }
};
BindGroups &DeviceGroups(engine::renderer::IDevice &);
}
