// Hi-Z pyramid (addons/hiz): layout, CPU reference and the compute shaders on
// WARP (DX11) against it; the Vulkan form only compiles (dxc).
#include "TestFramework.hpp"
#include "addons/hiz/HiZ.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "renderer/ShaderToolPaths.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <random>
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
using namespace engine::renderer::addons::hiz;

namespace {

void TestHiZLayout(test::TestContext& ctx)
{
    const HiZLayout l75 = ComputeHiZLayout(7u, 5u);
    CHECK_EQ(ctx, l75.mipCount, 3u);   // 4x3, 2x2, 1x1
    CHECK_EQ(ctx, l75.mips[0].width, 4u);
    CHECK_EQ(ctx, l75.mips[0].height, 3u);
    CHECK_EQ(ctx, l75.mips[1].width, 2u);
    CHECK_EQ(ctx, l75.mips[1].height, 2u);
    CHECK_EQ(ctx, l75.mips[2].width, 1u);
    CHECK_EQ(ctx, l75.mips[2].height, 1u);
    CHECK_EQ(ctx, l75.mips[1].firstElement, 12u);
    CHECK_EQ(ctx, l75.mips[2].firstElement, 16u);
    CHECK_EQ(ctx, l75.elementCount, 17u);

    const HiZLayout l11 = ComputeHiZLayout(1u, 1u);
    CHECK_EQ(ctx, l11.mipCount, 1u);
    CHECK_EQ(ctx, l11.mips[0].width, 1u);
    CHECK_EQ(ctx, l11.elementCount, 1u);

    CHECK_EQ(ctx, ComputeHiZLayout(0u, 4u).mipCount, 0u);

    // A wide view: 1920x1080 -> 960x540 ... 1x1.
    const HiZLayout hd = ComputeHiZLayout(1920u, 1080u);
    CHECK_EQ(ctx, hd.mips[0].width, 960u);
    CHECK_EQ(ctx, hd.mips[hd.mipCount - 1u].width, 1u);
    CHECK_EQ(ctx, hd.mips[hd.mipCount - 1u].height, 1u);
    CHECK_EQ(ctx, hd.mipCount, 11u);

    // Pixel p lies in texel p >> (mip + 1) of every mip (shaders/hiz_common.hlsl).
    for (uint32_t mip = 0u; mip < l75.mipCount; ++mip)
    {
        CHECK(ctx, (6u >> (mip + 1u)) < l75.mips[mip].width);
        CHECK(ctx, (4u >> (mip + 1u)) < l75.mips[mip].height);
    }

    const HiZLayoutConstants c = MakeHiZLayoutConstants(l75);
    CHECK_EQ(ctx, c.size[2], 3u);
    CHECK_EQ(ctx, c.mips[1][2], 12u);
}

std::vector<float> RandomDepth(uint32_t count, uint32_t seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> depth(0.0f, 1.0f);
    std::vector<float> out(count);
    for (float& d : out)
        d = depth(rng) < 0.15f ? 0.0f : depth(rng);   // some sky (0)
    return out;
}

// Every texel holds the nearest (max) and farthest (min) depth of exactly the
// pixels it covers: brute force over the pixel rectangle.
void CheckAgainstBruteForce(test::TestContext& ctx, const std::vector<float>& depth, uint32_t w, uint32_t h,
                            uint32_t samples, const std::vector<HiZTexel>& pyramid)
{
    const HiZLayout layout = ComputeHiZLayout(w, h);
    bool ok = pyramid.size() == layout.elementCount;
    for (uint32_t mip = 0u; ok && mip < layout.mipCount; ++mip)
    {
        const HiZMip& m = layout.mips[mip];
        const uint32_t span = 1u << (mip + 1u);
        for (uint32_t y = 0u; ok && y < m.height; ++y)
            for (uint32_t x = 0u; ok && x < m.width; ++x)
            {
                float nearDepth = 0.0f, farDepth = 1.0f;
                for (uint32_t py = y * span; py < std::min((y + 1u) * span, h); ++py)
                    for (uint32_t px = x * span; px < std::min((x + 1u) * span, w); ++px)
                        for (uint32_t s = 0u; s < samples; ++s)
                        {
                            const float d = depth[static_cast<size_t>(s) * w * h + py * w + px];
                            nearDepth = std::max(nearDepth, d);
                            farDepth = std::min(farDepth, d);
                        }
                const HiZTexel& t = pyramid[m.firstElement + y * m.width + x];
                ok = t.nearDepth == nearDepth && t.farDepth == farDepth;
                if (!ok)
                    std::fprintf(stderr, "test_hiz.cpp: %ux%u samples %u mip %u texel %u,%u: %g/%g, expected %g/%g\n",
                                 w, h, samples, mip, x, y, t.nearDepth, t.farDepth, nearDepth, farDepth);
            }
    }
    CHECK(ctx, ok);
}

void TestHiZCpuReference(test::TestContext& ctx)
{
    const uint32_t sizes[][2] = { { 7u, 5u }, { 1u, 1u }, { 1u, 9u }, { 16u, 16u }, { 33u, 17u } };
    uint32_t seed = 1u;
    for (const auto& size : sizes)
        for (const uint32_t samples : { 1u, 4u })
        {
            const std::vector<float> depth = RandomDepth(size[0] * size[1] * samples, seed++);
            CheckAgainstBruteForce(ctx, depth, size[0], size[1], samples,
                                   BuildHiZCpu(depth.data(), size[0], size[1], samples));
        }

    // A near box in one corner of a far floor: mip 0 near = the box, far = the floor.
    std::vector<float> plane(7u * 5u, 0.2f);
    plane[0] = 0.9f;
    const std::vector<HiZTexel> p = BuildHiZCpu(plane.data(), 7u, 5u, 1u);
    CHECK_EQ(ctx, p[0].nearDepth, 0.9f);
    CHECK_EQ(ctx, p[0].farDepth, 0.2f);
    CHECK_EQ(ctx, p[1].nearDepth, 0.2f);
    const HiZLayout layout = ComputeHiZLayout(7u, 5u);
    CHECK_EQ(ctx, p[layout.mips[2].firstElement].nearDepth, 0.9f);   // 1x1: whole view
    CHECK_EQ(ctx, p[layout.mips[2].firstElement].farDepth, 0.2f);
}

bool CompileCs(const std::string& source, assets::ShaderTargetProfile target, assets::CompiledShaderArtifact& out,
               const char* name)
{
    assets::ShaderAsset cs{};
    cs.debugName = name;
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = source;
    std::string error;
    const bool ok = ShaderCompiler::CompileForTarget(cs, target, out, &error);
    if (!ok)
        std::fprintf(stderr, "test_hiz.cpp: compile of %s failed: %s\n", name, error.c_str());
    return ok;
}

void TestHiZShadersCompileVulkan(test::TestContext& ctx)
{
    if (FindShaderTool(ShaderTool::Dxc).path.empty())
    {
        std::fprintf(stdout, "  # test_hiz.cpp: dxc.exe not found, Vulkan compile skipped\n");
        return;
    }
    assets::CompiledShaderArtifact a{}, b{}, c{};
    CHECK(ctx, CompileCs(kHiZFromDepthCsHlsl, assets::ShaderTargetProfile::Vulkan_SPIRV, a, "HiZFromDepthCS"));
    CHECK(ctx, CompileCs(std::string("#define KROM_HIZ_MSAA 1\n") + kHiZFromDepthCsHlsl,
                         assets::ShaderTargetProfile::Vulkan_SPIRV, b, "HiZFromDepthMsCS"));
    CHECK(ctx, CompileCs(kHiZDownsampleCsHlsl, assets::ShaderTargetProfile::Vulkan_SPIRV, c, "HiZDownsampleCS"));

    assets::ShaderAsset ps{};
    ps.debugName = "HiZDebugPS";
    ps.stage = assets::ShaderStage::Fragment;
    ps.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    ps.entryPoint = "main";
    ps.sourceCode = kHiZDebugPsHlsl;
    assets::CompiledShaderArtifact d{};
    std::string error;
    const bool psOk = ShaderCompiler::CompileForTarget(ps, assets::ShaderTargetProfile::Vulkan_SPIRV, d, &error);
    if (!psOk)
        std::fprintf(stderr, "test_hiz.cpp: HiZDebugPS: %s\n", error.c_str());
    CHECK(ctx, psOk);
}

// The compute shaders on WARP: depth texture in, pyramid buffer out, against the
// CPU reference for odd sizes (7x5, 1x1, 1x9, 33x17).
void TestHiZBuildOnWarp(test::TestContext& ctx)
{
    assets::CompiledShaderArtifact fromDepth{}, downsample{};
    const bool compiled =
        CompileCs(kHiZFromDepthCsHlsl, assets::ShaderTargetProfile::DirectX11_SM5, fromDepth, "HiZFromDepthCS") &&
        CompileCs(kHiZDownsampleCsHlsl, assets::ShaderTargetProfile::DirectX11_SM5, downsample, "HiZDownsampleCS");
    CHECK(ctx, compiled);
    if (!compiled)
        return;
    {
        assets::CompiledShaderArtifact ms{};
        CHECK(ctx, CompileCs(std::string("#define KROM_HIZ_MSAA 1\n") + kHiZFromDepthCsHlsl,
                             assets::ShaderTargetProfile::DirectX11_SM5, ms, "HiZFromDepthMsCS"));
    }

#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> command;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                   &device, nullptr, &command);
    CHECK(ctx, SUCCEEDED(hr));
    if (FAILED(hr))
        return;
    ComPtr<ID3D11ComputeShader> csFromDepth, csDownsample;
    CHECK(ctx, SUCCEEDED(device->CreateComputeShader(fromDepth.bytecode.data(), fromDepth.bytecode.size(), nullptr, &csFromDepth)));
    CHECK(ctx, SUCCEEDED(device->CreateComputeShader(downsample.bytecode.data(), downsample.bytecode.size(), nullptr, &csDownsample)));
    if (!csFromDepth || !csDownsample)
        return;

    const uint32_t sizes[][2] = { { 7u, 5u }, { 1u, 1u }, { 1u, 9u }, { 33u, 17u } };
    uint32_t seed = 40u;
    for (const auto& size : sizes)
    {
        const uint32_t w = size[0], h = size[1];
        const std::vector<float> depth = RandomDepth(w * h, seed++);
        const HiZLayout layout = ComputeHiZLayout(w, h);

        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1u;
        td.ArraySize = 1u;
        td.Format = DXGI_FORMAT_R32_FLOAT;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{ depth.data(), w * sizeof(float), 0u };
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> srv;
        bool ok = SUCCEEDED(device->CreateTexture2D(&td, &init, &tex)) &&
                  SUCCEEDED(device->CreateShaderResourceView(tex.Get(), nullptr, &srv));

        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = layout.elementCount * 8u;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        bd.StructureByteStride = 8u;
        ComPtr<ID3D11Buffer> pyramid, staging;
        ComPtr<ID3D11UnorderedAccessView> uav;
        ok = ok && SUCCEEDED(device->CreateBuffer(&bd, nullptr, &pyramid));
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_UNKNOWN;
        ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.NumElements = layout.elementCount;
        ok = ok && SUCCEEDED(device->CreateUnorderedAccessView(pyramid.Get(), &ud, &uav));
        D3D11_BUFFER_DESC sd = bd;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.BindFlags = 0u;
        sd.MiscFlags = 0u;
        sd.StructureByteStride = 0u;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ok = ok && SUCCEEDED(device->CreateBuffer(&sd, nullptr, &staging));
        CHECK(ctx, ok);
        if (!ok)
            return;

        ID3D11UnorderedAccessView* uavs[1] = { uav.Get() };
        command->CSSetUnorderedAccessViews(0u, 1u, uavs, nullptr);
        for (uint32_t mip = 0u; mip < layout.mipCount; ++mip)
        {
            HiZBuildConstants c{};
            c.srcWidth = mip == 0u ? w : layout.mips[mip - 1u].width;
            c.srcHeight = mip == 0u ? h : layout.mips[mip - 1u].height;
            c.dstWidth = layout.mips[mip].width;
            c.dstHeight = layout.mips[mip].height;
            c.srcFirst = mip == 0u ? 0u : layout.mips[mip - 1u].firstElement;
            c.dstFirst = layout.mips[mip].firstElement;
            D3D11_BUFFER_DESC cd{};
            cd.ByteWidth = 256u;
            cd.Usage = D3D11_USAGE_DEFAULT;
            cd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            unsigned char bytes[256]{};
            std::memcpy(bytes, &c, sizeof(c));
            D3D11_SUBRESOURCE_DATA cinit{ bytes, 0u, 0u };
            ComPtr<ID3D11Buffer> cb;
            if (FAILED(device->CreateBuffer(&cd, &cinit, &cb)))
            {
                CHECK(ctx, false);
                return;
            }
            ID3D11Buffer* cbs[1] = { cb.Get() };
            command->CSSetConstantBuffers(3u, 1u, cbs);
            if (mip == 0u)
            {
                ID3D11ShaderResourceView* srvs[1] = { srv.Get() };
                command->CSSetShaderResources(8u, 1u, srvs);
                command->CSSetShader(csFromDepth.Get(), nullptr, 0u);
            }
            else
            {
                command->CSSetShader(csDownsample.Get(), nullptr, 0u);
            }
            command->Dispatch((c.dstWidth + kHiZGroupSize - 1u) / kHiZGroupSize,
                              (c.dstHeight + kHiZGroupSize - 1u) / kHiZGroupSize, 1u);
        }
        ID3D11UnorderedAccessView* nullUav[1] = {};
        command->CSSetUnorderedAccessViews(0u, 1u, nullUav, nullptr);
        command->CopyResource(staging.Get(), pyramid.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(command->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)))
        {
            CHECK(ctx, false);
            return;
        }
        std::vector<HiZTexel> gpu(layout.elementCount);
        std::memcpy(gpu.data(), mapped.pData, gpu.size() * sizeof(HiZTexel));
        command->Unmap(staging.Get(), 0u);
        CheckAgainstBruteForce(ctx, depth, w, h, 1u, gpu);
        const std::vector<HiZTexel> cpu = BuildHiZCpu(depth.data(), w, h, 1u);
        bool same = cpu.size() == gpu.size();
        for (size_t i = 0u; same && i < cpu.size(); ++i)
            same = cpu[i].nearDepth == gpu[i].nearDepth && cpu[i].farDepth == gpu[i].farDepth;
        CHECK(ctx, same);
    }
#else
    std::fprintf(stdout, "  # test_hiz.cpp: no DX11 backend, WARP run skipped\n");
#endif
}

} // namespace

int RunHiZTests()
{
    engine::Debug::MinLevel = engine::LogLevel::Fatal;
    test::TestSuite suite("HiZ");
    suite.Add("Hi-Z layout: mip sizes, offsets, odd sizes", TestHiZLayout)
         .Add("Hi-Z CPU reference against brute force (odd sizes, MSAA)", TestHiZCpuReference)
         .Add("Hi-Z shaders compile for Vulkan", TestHiZShadersCompileVulkan)
         .Add("Hi-Z build on WARP (DX11) equals the CPU reference", TestHiZBuildOnWarp);
    return suite.Run();
}
