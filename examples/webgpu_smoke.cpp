#include "addons/webgpu/Context.hpp"
#ifdef __EMSCRIPTEN__
#include <emscripten/html5.h>
#else
#include <windows.h>
static HWND window;
static int presented;
#endif

static void Draw()
{
    auto &ctx = kromgpu::Get();
    ctx.instance.ProcessEvents();
    if (!ctx.ready || ctx.failed)
        return;
#ifdef __EMSCRIPTEN__
    // clang-format off
    int w = EM_ASM_INT({return Math.min(4096,innerWidth*devicePixelRatio);});
    // clang-format on
    // clang-format off
    int h = EM_ASM_INT({return Math.min(4096,innerHeight*devicePixelRatio);});
    // clang-format on
    if (ctx.width != unsigned(w) || ctx.height != unsigned(h))
        emscripten_set_canvas_element_size("#canvas", w, h);
    ctx.Resize(w, h);
#else
    RECT rect{};
    GetClientRect(window, &rect);
    ctx.Resize(rect.right, rect.bottom);
#endif
    auto view = ctx.Acquire();
    if (!view)
        return;
    static wgpu::RenderPipeline pipeline;
    if (!pipeline)
    {
        wgpu::ShaderSourceWGSL code{};
        code.code = R"(
struct Out { @builtin(position) pos: vec4f, @location(0) color: vec3f }
@vertex fn vs(@builtin(vertex_index) n: u32) -> Out {
    var p = array(vec2f(0,0.8), vec2f(-0.75,-0.65), vec2f(0.75,-0.65));
    var c = array(vec3f(1,0.4,0.1), vec3f(0.1,0.8,1), vec3f(0.5,0.2,1));
    return Out(vec4f(p[n],0,1),c[n]);
}
@fragment fn fs(i:Out) -> @location(0) vec4f { return vec4f(i.color,1); }
)";
        wgpu::ShaderModuleDescriptor md{};
        md.nextInChain = &code;
        auto module = ctx.device.CreateShaderModule(&md);
        wgpu::ColorTargetState target{};
        target.format = ctx.format;
        wgpu::FragmentState fragment{};
        fragment.module = module;
        fragment.targetCount = 1;
        fragment.targets = &target;
        wgpu::RenderPipelineDescriptor pd{};
        pd.vertex.module = module;
        pd.fragment = &fragment;
        pipeline = ctx.device.CreateRenderPipeline(&pd);
    }
    wgpu::RenderPassColorAttachment color{};
    color.view = view;
    color.loadOp = wgpu::LoadOp::Clear;
    color.storeOp = wgpu::StoreOp::Store;
    color.clearValue = {0.05, 0.08, 0.12, 1};
    wgpu::RenderPassDescriptor passDesc{};
    passDesc.colorAttachmentCount = 1;
    passDesc.colorAttachments = &color;
    auto encoder = ctx.device.CreateCommandEncoder();
    auto pass = encoder.BeginRenderPass(&passDesc);
    pass.SetPipeline(pipeline);
    pass.Draw(3);
    pass.End();
    auto buffer = encoder.Finish();
    ctx.device.GetQueue().Submit(1, &buffer);
    ctx.Present();
#ifndef __EMSCRIPTEN__
    ++presented;
#endif
}
int main(int argc, char **argv)
{
    auto &ctx = kromgpu::Get();
#ifdef __EMSCRIPTEN__
    // clang-format off
    EM_ASM({ document.querySelector("#status").textContent=String() });
    // clang-format on
    ctx.Start(nullptr);
    if (!ctx.failed)
        emscripten_set_main_loop(Draw, 0, 0);
#else
    const bool test = argc > 1 && std::string_view(argv[1]) == "--test";
    const auto start = GetTickCount64();
    window = CreateWindowW(L"STATIC", L"KROM WebGPU", WS_OVERLAPPEDWINDOW | (test ? 0 : WS_VISIBLE), CW_USEDEFAULT,
                           CW_USEDEFAULT, 960, 540, nullptr, nullptr, GetModuleHandle(nullptr), nullptr);
    if (!window)
        return 1;
    ctx.Start(window);
    MSG msg{};
    while (IsWindow(window) && !ctx.failed)
    {
        while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
            DispatchMessage(&msg);
        Draw();
        if (test && presented >= 5)
            return 0;
        if (test && GetTickCount64() - start > 30000)
            return 3;
        if (!ctx.ready || IsIconic(window))
            Sleep(10);
    }
#endif
    return ctx.failed ? 1 : 0;
}
