// The same KROM draw path runs in a Win32 swapchain and a WebGPU canvas.
// Run the native test from bin/ where the two generated WGSL files live.
#include "addons/webgpu/Context.hpp"
#include "addons/webgpu/Readback.hpp"
#include "renderer/IDevice.hpp"
#include <fstream>
#include <cstdio>
#include <bit>
#ifdef __EMSCRIPTEN__
#include <emscripten/html5.h>
#include <emscripten.h>
#else
#include <windows.h>
#endif

namespace
{
using namespace engine;
using namespace engine::renderer;
struct Vertex
{
    float x, y, z;
    float u, v;
    float color[4];
    float normal[3] = {0, 0, 1};
    float material[2] = {-1, 0};
    float border[4]{};
};

static constexpr Vertex vertices[] = {
    {-.9f, -.5f, .8f, 0, 1, {1, .5f, .3f, .85f}}, {.4f, -.5f, .8f, 1, 1, {1, .5f, .3f, .85f}},
    {-.9f, .8f, .8f, 0, 0, {1, .5f, .3f, .85f}},  {.4f, .8f, .8f, 1, 0, {1, .5f, .3f, .85f}},
    {-.4f, -.8f, .3f, 0, 1, {.3f, .8f, 1, 1}},    {.9f, -.8f, .3f, 1, 1, {.3f, .8f, 1, 1}},
    {-.4f, .5f, .3f, 0, 0, {.3f, .8f, 1, 1}},     {.9f, .5f, .3f, 1, 0, {.3f, .8f, 1, 1}}};
struct Probe
{
    std::unique_ptr<IDevice> device;
    std::unique_ptr<ISwapchain> surface;
    std::unique_ptr<IFence> fence;
    PipelineHandle pipeline;
    PipelineHandle offscreen;
    RenderTargetHandle target;
    uint32_t probeSize{};
    uint32_t verifiedSurfaces{};
    BufferHandle vb, ib, uniforms;
    TextureHandle texture;
    uint32_t sampler{}, frame{};
    template <class T> BufferHandle Upload(const T &value, BufferType type)
    {
        BufferDesc d{};
        d.byteSize = sizeof(value);
        d.type = type;
        auto h = device->CreateBuffer(d);
        if (!device->UploadBufferData(h, &value, sizeof(value)))
            return {};
        return h;
    }
    bool verified = false;
    bool TestStorageBindings()
    {
        const uint32_t input[] = {1, 4, 9, 16};
        auto source = Upload(input, BufferType::Structured);
        auto first = Upload(input, BufferType::Structured);
        auto second = Upload(input, BufferType::Structured);
        const uint32_t uniform[] = {2, 0, 0, 0};
        auto multiply = Upload(uniform, BufferType::Constant);
        auto add = Upload(uniform, BufferType::Constant);
        const char *shader = R"(
@group(0) @binding(0) var<uniform> multiplier:vec4u;
@group(0) @binding(1) var<uniform> increment:vec4u;
@group(0) @binding(16) var<storage, read> src:array<u32>;
@group(0) @binding(48) var<storage, read_write> a:array<u32>;
@group(0) @binding(49) var<storage, read_write> b:array<u32>;
@compute @workgroup_size(4) fn main(@builtin(global_invocation_id) id:vec3u) {
    a[id.x]=src[id.x]*multiplier.x;
    b[id.x]=a[id.x]+increment.x;
})";
        PipelineDesc d{};
        d.pipelineClass = PipelineClass::Compute;
        d.shaderStages.push_back({device->CreateShaderFromSource(shader, ShaderStageMask::Compute), ShaderStageMask::Compute});
        auto program = device->CreatePipeline(d);
        const uint32_t groups[] = {1, 1, 1};
        BufferDesc desc{};
        desc.type = BufferType::Raw;
        desc.usage = ResourceUsage::IndirectArgs;
        desc.byteSize = sizeof(groups);
        auto args = device->CreateBuffer(desc);
        if (!program || !source || !first || !second || !multiply || !add || !args ||
            !device->UploadBufferData(args, groups, sizeof(groups))) return false;
        auto cmd = device->CreateCommandList();
        cmd->Begin();
        cmd->SetPipeline(program);
        cmd->SetConstantBuffer(0, multiply, ShaderStageMask::Compute);
        cmd->SetConstantBuffer(1, add, ShaderStageMask::Compute);
        cmd->SetShaderResource(0, source, ShaderStageMask::Compute);
        cmd->SetUnorderedAccess(0, first, ShaderStageMask::Compute);
        cmd->SetUnorderedAccess(1, second, ShaderStageMask::Compute);
        cmd->DispatchIndirect(args, 0);
        cmd->End();
        cmd->Submit();
        return kromgpu::ReadBufferAsync(*device, second, [](auto values) {
            if (values.size()!=4 || values[0]!=4 || values[1]!=10 || values[2]!=20 || values[3]!=34)
                return kromgpu::Get().Error("Multiple storage binding mismatch", {});
            std::puts("KROM: verified multiple bindings and indirect dispatch");
        });
    }
    bool TestCompute()
    {
        const uint32_t input[] = {1, 4, 9, 16};
        auto data = Upload(input, BufferType::Structured);
        const char *wgsl = R"(
@group(0) @binding(48) var<storage, read_write> values:array<u32>;
@compute @workgroup_size(4) fn main(@builtin(global_invocation_id) id:vec3u) {
    values[id.x]=values[id.x]*2u+id.x;
})";
        PipelineDesc d{};
        d.pipelineClass = PipelineClass::Compute;
        d.shaderStages.push_back(
            {device->CreateShaderFromSource(wgsl, ShaderStageMask::Compute), ShaderStageMask::Compute});
        auto program = device->CreatePipeline(d);
        if (!program || !data)
            return false;
        auto cmd = device->CreateCommandList();
        cmd->Begin();
        cmd->SetPipeline(program);
        cmd->SetUnorderedAccess(0, data, ShaderStageMask::Compute);
        cmd->Dispatch(1, 1, 1);
        cmd->End();
        cmd->Submit();
        return kromgpu::ReadBufferAsync(*device, data, [this](auto result) {
            if (result.size() != 4 || result[0] != 2 || result[1] != 9 || result[2] != 20 || result[3] != 35)
                return kromgpu::Get().Error("Compute readback mismatch", {});
            verified = true;
            std::puts("KROM: verified compute result 2 9 20 35");
        });
    }
    bool Start()
    {
        DeviceFactory::Registry registry;
        device = registry.Create(DeviceFactory::BackendType::WebGPU);
        if (!device || !device->Initialize({}))
            return false;
        surface = device->CreateSwapchain({});
        fence = device->CreateFence();
        const uint32_t indices[] = {0, 1, 2, 2, 1, 3, 4, 5, 6, 6, 5, 7};
        vb = Upload(vertices, BufferType::Vertex);
        ib = Upload(indices, BufferType::Index);
        const math::Mat4 identity[2] = {math::Mat4::Identity(), {}};
        uniforms = Upload(identity, BufferType::Constant);
        TextureDesc td{};
        td.width = td.height = 2;
        texture = device->CreateTexture(td);
        uint32_t pixels[] = {0xffffffff, 0xff2070ff, 0xffffbf30, 0xff141414};
        device->UploadTextureData(texture, pixels, sizeof(pixels));
        SamplerDesc sd{};
        sd.magFilter = sd.minFilter = FilterMode::Nearest;
        sampler = device->CreateSampler(sd);
        PipelineDesc pd{};
        for (auto stage : {ShaderStageMask::Vertex, ShaderStageMask::Fragment})
        {
            const auto *path = stage == ShaderStageMask::Vertex ? "web_forward.vs.wgsl" : "web_forward.ps.wgsl";
            std::ifstream in(path);
            if (!in)
                return false;
            std::string source{std::istreambuf_iterator<char>(in), {}};
            pd.shaderStages.push_back({device->CreateShaderFromSource(source, stage), stage});
        }
        pd.vertexLayout.bindings = {{0, sizeof(Vertex)}};
        pd.vertexLayout.attributes = {{VertexSemantic::Position, Format::RGB32_FLOAT, 0, offsetof(Vertex, x)},
                                      {VertexSemantic::TexCoord0, Format::RG32_FLOAT, 0, offsetof(Vertex, u)},
                                      {VertexSemantic::Normal, Format::RGB32_FLOAT, 0, offsetof(Vertex, normal)},
                                      {VertexSemantic::TexCoord1, Format::RG32_FLOAT, 0, offsetof(Vertex, material)},
                                      {VertexSemantic::Tangent, Format::RGBA32_FLOAT, 0, offsetof(Vertex, border)},
                                      {VertexSemantic::Color0, Format::RGBA32_FLOAT, 0, offsetof(Vertex, color)}};
        pd.colorFormat = surface->GetBackbufferFormat();
        pd.blendStates[0].blendEnable = true;
        pd.blendStates[0].srcBlend = BlendFactor::SrcAlpha;
        pd.blendStates[0].dstBlend = BlendFactor::InvSrcAlpha;
        pipeline = device->CreatePipeline(pd);
        pd.colorFormat = Format::RGBA8_UNORM;
        offscreen = device->CreatePipeline(pd);
        return pipeline && offscreen && uniforms && ib && vb && TestCompute() && TestStorageBindings();
    }
    bool Draw(uint32_t w, uint32_t h)
    {
        auto &ctx = kromgpu::Get();
        ctx.instance.ProcessEvents();
        if (ctx.failed)
            return false;
        if (!ctx.ready)
            return true;
        if (!device && !Start())
        {
            ctx.Error("KROM WebGPU startup failed", {});
            return false;
        }
        if (!w || !h || frame >= fence->GetValue() + 2)
            return true;
        bool changed = w != surface->GetWidth() || h != surface->GetHeight();
        if (changed)
            surface->Resize(w, h);
        if (changed || !target)
        {
            if (target) device->DestroyRenderTarget(target);
            RenderTargetDesc d{};
            d.colorFormat = Format::RGBA8_UNORM;
            probeSize = probeSize == 64 ? 128 : 64;
            d.width = d.height = probeSize;
            target = device->CreateRenderTarget(d);
            if (!target) return false;
        }
        if (!surface->AcquireForFrame())
            return !surface->NeedsRecreate();
        device->BeginFrame();
        auto cmd = device->CreateCommandList();
        cmd->Begin();
        ICommandList::RenderPassBeginInfo pass{};
        pass.renderTarget = target;
        cmd->BeginRenderPass(pass);
        cmd->SetPipeline(offscreen);
        cmd->SetVertexBuffer(0, vb);
        cmd->SetIndexBuffer(ib);
        cmd->SetConstantBuffer(0, uniforms, ShaderStageMask::Vertex | ShaderStageMask::Fragment);
        cmd->SetShaderResource(0, texture, ShaderStageMask::Fragment);
        cmd->SetSampler(0, sampler, ShaderStageMask::Fragment);
        cmd->DrawIndexed(6);
        cmd->DrawIndexed(6, 1, 6);
        cmd->EndRenderPass();
        cmd->BeginRenderPass({});
        cmd->SetPipeline(pipeline);
        cmd->SetVertexBuffer(0,vb);
        cmd->SetIndexBuffer(ib);
        cmd->SetConstantBuffer(0,uniforms,ShaderStageMask::Vertex | ShaderStageMask::Fragment);
        cmd->SetShaderResource(0,device->GetRenderTargetColorTexture(target),ShaderStageMask::Fragment);
        cmd->SetSampler(0,sampler,ShaderStageMask::Fragment);
        cmd->DrawIndexed(12);
        cmd->EndRenderPass();
        cmd->End();
        cmd->Submit();
        if (!frame || changed)
        {
            auto check = [this,n=probeSize](bool depth) {
                return [this,n,depth](std::span<const uint32_t> data) {
                    if (data.size()!=n*n) return kromgpu::Get().Error("Missing offscreen data",{});
                    auto center = data[n/2*n+n/2];
                    auto farPixel = data[3*n/4*n+3*n/4];
                    if (depth ? std::abs(std::bit_cast<float>(center)-.8f)>1e-5f ||
                                std::abs(std::bit_cast<float>(farPixel)-.3f)>1e-5f
                              : center==data[0] || farPixel==data[0] || center==farPixel)
                        return kromgpu::Get().Error("Incorrect offscreen color or depth",{});
                    verifiedSurfaces |= 1u << ((n==128 ? 2 : 0) + int(depth));
                    std::printf("KROM: verified offscreen %s %u\n",depth?"depth":"color",n);
                };
            };
            if (!kromgpu::ReadTexture32Async(*device,device->GetRenderTargetColorTexture(target),check(false)) ||
                !kromgpu::ReadTexture32Async(*device,device->GetRenderTargetDepthTexture(target),check(true)))
                return false;
        }
        fence->Signal(++frame);
        surface->Present(true);
        device->EndFrame();
        if (frame == 1)
            std::puts("KROM: submitted indexed WebGPU quads");
        return device->GetDrawCallCount() == 3;
    }
};
} // namespace
int main(int argc, char **argv)
{
    static Probe probe;
#ifdef __EMSCRIPTEN__
    // clang-format off
    EM_ASM({ document.querySelector("#status").textContent=String() });
    // clang-format on
    kromgpu::Get().Start(nullptr);
    emscripten_request_animation_frame_loop(
        [](double, void *) {
            // clang-format off
        int w=EM_ASM_INT({return innerWidth}),h=EM_ASM_INT({return innerHeight});
            // clang-format on
            if (w != int(kromgpu::Get().width) || h != int(kromgpu::Get().height))
                emscripten_set_canvas_element_size("#canvas", w, h);
            return probe.Draw(w, h);
        },
        nullptr);
#else
    bool test = argc > 1 && std::string_view(argv[1]) == "--test";
    HWND win = CreateWindowW(L"STATIC", L"KROM WebGPU", WS_OVERLAPPEDWINDOW | (test ? 0 : WS_VISIBLE), CW_USEDEFAULT,
                             CW_USEDEFAULT, 960, 540, nullptr, nullptr, GetModuleHandle(nullptr), nullptr);
    if (!win)
        return 1;
    auto &ctx = kromgpu::Get();
    ctx.Start(win);
    const auto start = GetTickCount64();
    while (IsWindow(win))
    {
        MSG msg{};
        while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
            DispatchMessage(&msg);
        RECT r{};
        GetClientRect(win, &r);
        if (!probe.Draw(test ? 640 + probe.frame % 21 : r.right, test ? 400 : r.bottom))
            return 2;
        if (test && probe.verified && probe.verifiedSurfaces==15 && probe.fence && probe.fence->GetValue() >= 21)
            return 0;
        if (test && GetTickCount64() - start > 30000)
            return 3;
        Sleep(5);
    }
#endif
    return 0;
}
