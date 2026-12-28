#pragma once
#include <webgpu/webgpu_cpp.h>
#include <atomic>

namespace kromgpu
{
enum class Status { Initializing, Ready, Unavailable, Outdated, Validation, OutOfMemory, Lost, Shutdown, Failed };
struct Context
{
    wgpu::Instance instance;
    wgpu::Adapter adapter;
    wgpu::Device device;
    wgpu::Surface surface;
    wgpu::TextureFormat format{};
    uint32_t width{}, height{};
    std::atomic_bool failed{};
    std::atomic<Status> state{Status::Initializing};
    std::atomic_uint64_t generation{};
    bool ready{};
    void Stop();
    void Start(void *hwnd);
    void Resize(uint32_t w, uint32_t h);
    wgpu::TextureView Acquire();
    void Present();
    void Error(const char *reason, wgpu::StringView message);
};
Context &Get();
} // namespace kromgpu
