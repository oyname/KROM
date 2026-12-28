#include "Context.hpp"
#include <cstdio>
#include <string>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#else
#include <windows.h>
#endif

namespace kromgpu
{
Context &Get()
{
    // Lives as long as asynchronous callbacks can arrive.
    static auto *ctx = new Context;
    return *ctx;
}
void Context::Error(const char *reason, wgpu::StringView message)
{
    if (state != Status::Lost && state != Status::OutOfMemory) state = Status::Failed;
    failed = true;
    std::string text(reason);
    if (message.data)
        text += ": " + std::string(std::string_view(message));
#ifdef __EMSCRIPTEN__
    if (EM_ASM_INT({
        return Module['kromOriginalTextures'] && Module['kromOriginalTextures'](UTF8ToString($0)) ? 1 : 0;
    },text.c_str())) return;
#endif
    fprintf(stderr, "%s\n", text.c_str());
#ifdef __EMSCRIPTEN__
    // clang-format off
    EM_ASM({
        const p = document.createElement('pre');
        p.textContent = UTF8ToString($0);
        const button=document.createElement('button');
        button.textContent='Neu starten';
        button.onclick=()=>location.reload();
        p.append(' ',button);
        document.getElementById('status').textContent=String();
        document.body.prepend(p);
    }, text.c_str());
// clang-format on
#endif
}
void Context::Stop()
{
    ++generation;
    ready = false;
    state = Status::Shutdown;
    width = height = 0;
    surface = nullptr;
    device = nullptr;
    adapter = nullptr;
}
void Context::Start(void *hwnd)
{
    Stop();
    failed = false;
    state = Status::Initializing;
    const auto epoch = generation.load();
    instance = wgpu::CreateInstance();
    wgpu::SurfaceDescriptor sd{};
#ifdef __EMSCRIPTEN__
    // clang-format off
    if (!EM_ASM_INT({return !!navigator.gpu;})) {
        // clang-format on
        Error("WebGPU unavailable. Check HTTPS and hardware acceleration", {});
        return;
    }
    wgpu::EmscriptenSurfaceSourceCanvasHTMLSelector source{};
    source.selector = "#canvas";
#else
    wgpu::SurfaceSourceWindowsHWND source{};
    source.hinstance = GetModuleHandle(nullptr);
    source.hwnd = hwnd;
#endif
    sd.nextInChain = &source;
    surface = instance.CreateSurface(&sd);
    wgpu::RequestAdapterOptions options{};
    options.compatibleSurface = surface;
#ifndef __EMSCRIPTEN__
    options.backendType = wgpu::BackendType::D3D12;
#endif
    instance.RequestAdapter(
        &options, wgpu::CallbackMode::AllowProcessEvents,
        [this, epoch](wgpu::RequestAdapterStatus status, wgpu::Adapter a, wgpu::StringView message) {
            if (generation != epoch) return;
            if (status != wgpu::RequestAdapterStatus::Success)
                return Error("Adapter", message);
            adapter = std::move(a);
            wgpu::DeviceDescriptor desc{};
            wgpu::FeatureName features[2]{};
            if (adapter.HasFeature(wgpu::FeatureName::IndirectFirstInstance))
                features[desc.requiredFeatureCount++] = wgpu::FeatureName::IndirectFirstInstance;
            desc.requiredFeatures = features;
#ifdef __EMSCRIPTEN__
            const auto bc = wgpu::FeatureName::TextureCompressionBC;
            if (EM_ASM_INT({ return Module['kromBC'] ? 1 : 0; }))
            {
                if (!adapter.HasFeature(bc)) return Error("BC unavailable on selected adapter",{});
                features[desc.requiredFeatureCount++] = bc;
            }
#endif
            desc.SetUncapturedErrorCallback([](const wgpu::Device &source, wgpu::ErrorType type, wgpu::StringView msg) {
                if (source.Get() != Get().device.Get() || Get().failed) return;
                if (type == wgpu::ErrorType::Validation)
                {
                    Get().state = Status::Validation;
                    fprintf(stderr, "WebGPU validation: %s\n", std::string(std::string_view(msg)).c_str());
                    return;
                }
                if (type == wgpu::ErrorType::OutOfMemory) Get().state = Status::OutOfMemory;
                Get().Error("WebGPU device error", msg);
            });
            desc.SetDeviceLostCallback(
                wgpu::CallbackMode::AllowProcessEvents,
                [this, epoch](const wgpu::Device &, wgpu::DeviceLostReason, wgpu::StringView msg) {
                    if (generation == epoch && !failed)
                    {
                        state = Status::Lost;
                        Error("Device lost. Restart game", msg);
                    }
                });
            adapter.RequestDevice(
                &desc, wgpu::CallbackMode::AllowProcessEvents,
                [this, epoch](wgpu::RequestDeviceStatus s, wgpu::Device d, wgpu::StringView msg) {
                    if (generation != epoch || failed) return;
                    if (s != wgpu::RequestDeviceStatus::Success)
                        return Error("Device", msg);
                    device = std::move(d);
#ifdef __EMSCRIPTEN__
                    if (EM_ASM_INT({ return Module['kromBC'] ? 1 : 0; }) &&
                        !device.HasFeature(wgpu::FeatureName::TextureCompressionBC))
                        return Error("BC unavailable on selected device",{});
#endif
                    wgpu::SurfaceCapabilities caps{};
                    if (surface.GetCapabilities(adapter, &caps) != wgpu::Status::Success || !caps.formatCount)
                        return Error("No surface formats", {});
                    format = caps.formats[0];
                    wgpu::Limits supported{}, enabled{};
                    adapter.GetLimits(&supported);
                    device.GetLimits(&enabled);
                    printf("WebGPU ready. Adapter/device maxTextureDimension2D %u/%u, bind groups %u/%u\n",
                           supported.maxTextureDimension2D, enabled.maxTextureDimension2D, supported.maxBindGroups,
                           enabled.maxBindGroups);
                    state = Status::Ready;
                    ready = true;
                });
        });
}
void Context::Resize(uint32_t w, uint32_t h)
{
    if (width == w && height == h)
        return;
    width = w;
    height = h;
    if (!width || !height)
        return;
    wgpu::SurfaceConfiguration sc{};
    sc.device = device;
    sc.format = format;
    sc.width = width;
    sc.height = height;
    sc.presentMode = wgpu::PresentMode::Fifo;
    surface.Configure(&sc);
}
wgpu::TextureView Context::Acquire()
{
    if (!width || !height || failed)
        return {};
    wgpu::SurfaceTexture current{};
    surface.GetCurrentTexture(&current);
    switch (current.status)
    {
    case wgpu::SurfaceGetCurrentTextureStatus::SuccessOptimal:
    case wgpu::SurfaceGetCurrentTextureStatus::SuccessSuboptimal:
        state = Status::Ready;
        return current.texture.CreateView();
    case wgpu::SurfaceGetCurrentTextureStatus::Timeout:
        state = Status::Unavailable;
        return {};
    case wgpu::SurfaceGetCurrentTextureStatus::Outdated: {
        state = Status::Outdated;
        auto w = width;
        width = 0;
        Resize(w, height);
        return {};
    }
    default:
        Error("Surface lost. Restart game", {});
        return {};
    }
}
void Context::Present()
{
#ifndef __EMSCRIPTEN__
    surface.Present();
#endif
}
} // namespace kromgpu
