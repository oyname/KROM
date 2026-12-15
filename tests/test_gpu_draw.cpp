// GPU-driven drawing: indirect draws with arguments written by a compute shader
// (WARP, DX11) against the direct draw; the Vulkan form of the shader compiles.
#include "TestFramework.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "renderer/RendererTypes.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "renderer/ShaderToolPaths.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <wrl/client.h>
#endif

using namespace engine;
using namespace engine::renderer;

namespace {

// Writes two DrawIndexedIndirectArgs records: a triangle with two instances and
// the same triangle with no instance.
const char* const kWriteArgsCs = R"(
RWByteAddressBuffer outArgs : register(u0);
[numthreads(1, 1, 1)]
void main()
{
    outArgs.Store4(0u, uint4(3u, 2u, 0u, 0u));
    outArgs.Store(16u, 0u);
    outArgs.Store4(20u, uint4(3u, 0u, 0u, 0u));
    outArgs.Store(36u, 0u);
}
)";

// Instance 0 covers the left half of the clip space, instance 1 the right half.
const char* const kTriangleVs = R"(
float4 main(uint vid : SV_VertexID, uint iid : SV_InstanceID) : SV_POSITION
{
    const float2 p[3] = { float2(-1.0f, -1.0f), float2(-1.0f, 3.0f), float2(3.0f, -1.0f) };
    const float2 v = p[vid] * float2(0.5f, 1.0f) + float2(iid == 0u ? -0.5f : 0.5f, 0.0f);
    return float4(v.x - 0.25f, v.y, 0.0f, 1.0f);
}
)";

const char* const kTrianglePs = R"(
float4 main() : SV_TARGET { return float4(1.0f, 0.5f, 0.25f, 1.0f); }
)";

bool Compile(const char* source, assets::ShaderStage stage, assets::ShaderTargetProfile target,
             assets::CompiledShaderArtifact& out, const char* name)
{
    assets::ShaderAsset shader{};
    shader.debugName = name;
    shader.stage = stage;
    shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    shader.entryPoint = "main";
    shader.sourceCode = source;
    std::string error;
    const bool ok = ShaderCompiler::CompileForTarget(shader, target, out, &error);
    if (!ok)
        std::fprintf(stderr, "test_gpu_draw.cpp: %s: %s\n", name, error.c_str());
    return ok;
}

void TestWriteArgsCompilesVulkan(test::TestContext& ctx)
{
    if (FindShaderTool(ShaderTool::Dxc).path.empty())
    {
        std::fprintf(stdout, "  # test_gpu_draw.cpp: dxc.exe not found, Vulkan compile skipped\n");
        return;
    }
    assets::CompiledShaderArtifact cs{};
    CHECK(ctx, Compile(kWriteArgsCs, assets::ShaderStage::Compute, assets::ShaderTargetProfile::Vulkan_SPIRV, cs,
                       "WriteArgsCS"));
}

void TestIndirectDrawOnWarp(test::TestContext& ctx)
{
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    using Microsoft::WRL::ComPtr;
    assets::CompiledShaderArtifact cs{}, vs{}, ps{};
    const auto target = assets::ShaderTargetProfile::DirectX11_SM5;
    const bool compiled = Compile(kWriteArgsCs, assets::ShaderStage::Compute, target, cs, "WriteArgsCS") &&
                          Compile(kTriangleVs, assets::ShaderStage::Vertex, target, vs, "TriangleVS") &&
                          Compile(kTrianglePs, assets::ShaderStage::Fragment, target, ps, "TrianglePS");
    CHECK(ctx, compiled);
    if (!compiled)
        return;

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                 &device, nullptr, &context)))
    {
        CHECK(ctx, false);
        return;
    }
    ComPtr<ID3D11ComputeShader> csObj;
    ComPtr<ID3D11VertexShader> vsObj;
    ComPtr<ID3D11PixelShader> psObj;
    bool ok = SUCCEEDED(device->CreateComputeShader(cs.bytecode.data(), cs.bytecode.size(), nullptr, &csObj)) &&
              SUCCEEDED(device->CreateVertexShader(vs.bytecode.data(), vs.bytecode.size(), nullptr, &vsObj)) &&
              SUCCEEDED(device->CreatePixelShader(ps.bytecode.data(), ps.bytecode.size(), nullptr, &psObj));

    // The argument buffer as KROM makes it: Raw, UAV and DRAWINDIRECT_ARGS.
    D3D11_BUFFER_DESC ad{};
    ad.ByteWidth = 64u;
    ad.Usage = D3D11_USAGE_DEFAULT;
    ad.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    ad.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS | D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
    ComPtr<ID3D11Buffer> args;
    ComPtr<ID3D11UnorderedAccessView> argsUav;
    ok = ok && SUCCEEDED(device->CreateBuffer(&ad, nullptr, &args));
    D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
    ud.Format = DXGI_FORMAT_R32_TYPELESS;
    ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    ud.Buffer.NumElements = 16u;
    ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
    ok = ok && SUCCEEDED(device->CreateUnorderedAccessView(args.Get(), &ud, &argsUav));

    const uint16_t indices[3] = { 0u, 1u, 2u };
    D3D11_BUFFER_DESC id{};
    id.ByteWidth = sizeof(indices);
    id.Usage = D3D11_USAGE_DEFAULT;
    id.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA iinit{ indices, 0u, 0u };
    ComPtr<ID3D11Buffer> ib;
    ok = ok && SUCCEEDED(device->CreateBuffer(&id, &iinit, &ib));

    constexpr UINT kSize = 32u;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = kSize;
    td.Height = kSize;
    td.MipLevels = 1u;
    td.ArraySize = 1u;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1u;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> rt, staging;
    ComPtr<ID3D11RenderTargetView> rtv;
    ok = ok && SUCCEEDED(device->CreateTexture2D(&td, nullptr, &rt)) &&
         SUCCEEDED(device->CreateRenderTargetView(rt.Get(), nullptr, &rtv));
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0u;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ok = ok && SUCCEEDED(device->CreateTexture2D(&td, nullptr, &staging));
    CHECK(ctx, ok);
    if (!ok)
        return;

    // Compute writes the arguments.
    ID3D11UnorderedAccessView* uavs[1] = { argsUav.Get() };
    context->CSSetUnorderedAccessViews(0u, 1u, uavs, nullptr);
    context->CSSetShader(csObj.Get(), nullptr, 0u);
    context->Dispatch(1u, 1u, 1u);
    ID3D11UnorderedAccessView* noUav[1] = {};
    context->CSSetUnorderedAccessViews(0u, 1u, noUav, nullptr);

    D3D11_VIEWPORT vp{ 0.0f, 0.0f, float(kSize), float(kSize), 0.0f, 1.0f };
    context->RSSetViewports(1u, &vp);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R16_UINT, 0u);
    context->VSSetShader(vsObj.Get(), nullptr, 0u);
    context->PSSetShader(psObj.Get(), nullptr, 0u);
    ID3D11RenderTargetView* rtvs[1] = { rtv.Get() };
    context->OMSetRenderTargets(1u, rtvs, nullptr);

    const auto render = [&](int mode) -> std::vector<uint32_t>
    {
        const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        context->ClearRenderTargetView(rtv.Get(), clear);
        if (mode == 0)
            context->DrawIndexedInstanced(3u, 2u, 0u, 0, 0u);
        else
            context->DrawIndexedInstancedIndirect(args.Get(), mode == 1 ? 0u : 20u);
        context->CopyResource(staging.Get(), rt.Get());
        std::vector<uint32_t> pixels(kSize * kSize, 0u);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)))
        {
            for (UINT y = 0u; y < kSize; ++y)
                std::memcpy(&pixels[y * kSize], static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch,
                            kSize * 4u);
            context->Unmap(staging.Get(), 0u);
        }
        return pixels;
    };
    const std::vector<uint32_t> direct = render(0);
    const std::vector<uint32_t> indirect = render(1);
    const std::vector<uint32_t> none = render(2);
    size_t covered = 0u, noneCovered = 0u;
    for (size_t i = 0u; i < direct.size(); ++i)
    {
        covered += direct[i] != 0u;
        noneCovered += none[i] != 0u;
    }
    CHECK(ctx, covered > kSize * kSize / 4u);   // both instances drew
    CHECK(ctx, direct == indirect);
    CHECK_EQ(ctx, noneCovered, size_t(0u));     // instanceCount 0 draws nothing
#else
    (void)ctx;
    std::fprintf(stdout, "  # test_gpu_draw.cpp: no DX11 backend, WARP run skipped\n");
#endif
}

} // namespace

int RunGpuDrawTests()
{
    engine::Debug::MinLevel = engine::LogLevel::Fatal;
    test::TestSuite suite("GpuDraw");
    suite.Add("Indirect args compute shader compiles for Vulkan", TestWriteArgsCompilesVulkan)
         .Add("Indirect draw from compute-written args equals the direct draw (WARP)", TestIndirectDrawOnWarp);
    return suite.Run();
}
