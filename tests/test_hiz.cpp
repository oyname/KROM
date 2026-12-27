// Hi-Z pyramid (addons/hiz): layout, CPU reference and the compute shaders on
// WARP (DX11) against it; the Vulkan form only compiles (dxc).
#include "TestFramework.hpp"
#include "addons/hiz/HiZ.hpp"
#include "addons/ssr/SsrPass.hpp"
#include "addons/ssr/SsrTraceCpu.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "renderer/ShaderToolPaths.hpp"

#include <algorithm>
#include <array>
#include <cmath>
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
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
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

// ─── SSR Hi-Z trace (addons/ssr/SsrTraceCpu.hpp) ─────────────────────────────

// View space: camera at the origin looking along +z, reversed infinite
// projection: clip = (x, y, kNear, z), ndc depth = kNear / z (sky = 0).
constexpr float kSsrNear = 0.1f;

struct SsrScene
{
    uint32_t w = 0u, h = 0u;
    std::vector<float> depth;
};

// Floor below the horizon or sky, plus boxes of constant depth (some thin).
SsrScene MakeSsrScene(uint32_t w, uint32_t h, std::mt19937& rng, bool sky)
{
    SsrScene s{ w, h, std::vector<float>(size_t(w) * h, 0.0f) };
    std::uniform_real_distribution<float> u01(0.0f, 1.0f);
    for (uint32_t y = 0u; y < h; ++y)
    {
        const float ndcY = 1.0f - 2.0f * (float(y) + 0.5f) / float(h);
        for (uint32_t x = 0u; x < w; ++x)
            s.depth[size_t(y) * w + x] = (!sky && ndcY < -0.05f) ? kSsrNear / (1.5f / -ndcY) : 0.0f;
    }
    const int boxes = sky ? 0 : int(2 + rng() % 8u);
    for (int b = 0; b < boxes; ++b)
    {
        const uint32_t x0 = rng() % w, y0 = rng() % h;
        const uint32_t bw = 1u + rng() % std::max(1u, (u01(rng) < 0.3f ? 3u : w / 3u));
        const uint32_t bh = 1u + rng() % std::max(1u, h / 3u);
        const float z = 1.0f + 40.0f * u01(rng);
        for (uint32_t y = y0; y < std::min(h, y0 + bh); ++y)
            for (uint32_t x = x0; x < std::min(w, x0 + bw); ++x)
                s.depth[size_t(y) * w + x] = std::max(s.depth[size_t(y) * w + x], kSsrNear / z);
    }
    return s;
}

struct SsrRayCpu { float o[4], r[4]; };

SsrRayCpu RandomSsrRay(std::mt19937& rng)
{
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    const float oz = 1.0f + 9.0f * (u(rng) * 0.5f + 0.5f);
    float d[3] = { u(rng), u(rng), u(rng) * 1.2f };   // also towards the camera (w <= 0 later)
    const float len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) + 1e-6f;
    SsrRayCpu ray{};
    ray.o[0] = u(rng) * oz * 0.9f; ray.o[1] = u(rng) * oz * 0.9f; ray.o[2] = kSsrNear; ray.o[3] = oz;
    ray.r[0] = d[0] / len; ray.r[1] = d[1] / len; ray.r[2] = 0.0f; ray.r[3] = d[2] / len;
    return ray;
}

// Hi-Z mode only skips steps that would all find the scene behind the ray: its
// result equals the linear march with the same steps, for random scenes, odd
// sizes, rays leaving the screen and rays turning towards the camera.
void TestSsrHiZTraceMatchesLinear(test::TestContext& ctx)
{
    std::mt19937 rng(7u);
    std::uniform_real_distribution<float> u01(0.0f, 1.0f);
    const uint32_t sizes[][2] = { { 97u, 61u }, { 160u, 90u }, { 33u, 17u }, { 1u, 1u }, { 256u, 3u } };
    uint64_t fetchesLinear = 0u, fetchesHiZ = 0u;
    int hits = 0, rays = 0;
    for (const auto& size : sizes)
        for (int scene = 0; scene < 12; ++scene)
        {
            const SsrScene s = MakeSsrScene(size[0], size[1], rng, scene == 0);
            const HiZLayout layout = ComputeHiZLayout(s.w, s.h);
            const std::vector<HiZTexel> pyramid = BuildHiZCpu(s.depth.data(), s.w, s.h, 1u);
            for (int k = 0; k < 200; ++k)
            {
                const SsrRayCpu ray = RandomSsrRay(rng);
                const float jitter = u01(rng);
                const float maxDistance = 0.5f + 60.0f * u01(rng);
                const float thickness = 0.05f + 0.5f * u01(rng);
                const auto lin = engine::renderer::addons::ssr::SsrTraceCpu(
                    s.depth.data(), s.w, s.h, nullptr, nullptr, ray.o, ray.r, 96, maxDistance, jitter, kSsrNear, thickness);
                const auto hz = engine::renderer::addons::ssr::SsrTraceCpu(
                    s.depth.data(), s.w, s.h, &layout, &pyramid, ray.o, ray.r, 96, maxDistance, jitter, kSsrNear, thickness);
                CHECK(ctx, hz.hitStep == lin.hitStep);
                CHECK(ctx, hz.frontT == lin.frontT);
                CHECK(ctx, hz.iterations <= 96u);
                CHECK(ctx, hz.depthFetches <= lin.depthFetches);
                fetchesLinear += lin.depthFetches;
                fetchesHiZ += hz.depthFetches;
                hits += lin.hitStep >= 0 ? 1 : 0;
                ++rays;
            }
        }
    std::printf("    SSR Hi-Z: %d rays, %d hits, depth fetches %.1f -> %.1f per ray\n", rays, hits,
                double(fetchesLinear) / rays, double(fetchesHiZ) / rays);
    CHECK(ctx, hits > rays / 20);
    CHECK(ctx, fetchesHiZ < fetchesLinear);
}

// A ray through open space (sky, the ray stays on screen) reads the depth only a
// few times; every iteration moves on, so the loop never runs out of iterations.
void TestSsrHiZTraceOpenSpace(test::TestContext& ctx)
{
    std::mt19937 rng(3u);
    const SsrScene s = MakeSsrScene(128u, 72u, rng, true);
    const HiZLayout layout = ComputeHiZLayout(s.w, s.h);
    const std::vector<HiZTexel> pyramid = BuildHiZCpu(s.depth.data(), s.w, s.h, 1u);
    const SsrRayCpu ray{ { 0.0f, 0.0f, kSsrNear, 2.0f }, { 0.1f, 0.05f, 0.0f, 0.99f } };
    const auto lin = engine::renderer::addons::ssr::SsrTraceCpu(s.depth.data(), s.w, s.h, nullptr, nullptr,
                                                                ray.o, ray.r, 96, 50.0f, 0.5f, kSsrNear, 0.01f);
    const auto hz = engine::renderer::addons::ssr::SsrTraceCpu(s.depth.data(), s.w, s.h, &layout, &pyramid,
                                                               ray.o, ray.r, 96, 50.0f, 0.5f, kSsrNear, 0.01f);
    CHECK(ctx, lin.hitStep < 0 && hz.hitStep < 0);
    CHECK(ctx, lin.depthFetches == 96u);
    CHECK(ctx, hz.depthFetches * 4u < lin.depthFetches);
    CHECK(ctx, hz.frontT == lin.frontT);

    // Checkerboard of near and sky: every skip of two steps fails somewhere.
    SsrScene c{ 64u, 64u, std::vector<float>(64u * 64u, 0.0f) };
    for (uint32_t y = 0u; y < c.h; ++y)
        for (uint32_t x = 0u; x < c.w; ++x)
            c.depth[size_t(y) * c.w + x] = ((x / 3u + y / 3u) & 1u) ? kSsrNear / 1.2f : 0.0f;
    const HiZLayout cl = ComputeHiZLayout(c.w, c.h);
    const std::vector<HiZTexel> cp = BuildHiZCpu(c.depth.data(), c.w, c.h, 1u);
    for (int k = 0; k < 500; ++k)
    {
        const SsrRayCpu r = RandomSsrRay(rng);
        const auto a = engine::renderer::addons::ssr::SsrTraceCpu(c.depth.data(), c.w, c.h, nullptr, nullptr,
                                                                  r.o, r.r, 96, 20.0f, 0.3f, kSsrNear, 0.5f);
        const auto b = engine::renderer::addons::ssr::SsrTraceCpu(c.depth.data(), c.w, c.h, &cl, &cp,
                                                                  r.o, r.r, 96, 20.0f, 0.3f, kSsrNear, 0.5f);
        CHECK(ctx, a.hitStep == b.hitStep && a.frontT == b.frontT);
        CHECK(ctx, b.iterations <= 96u);
    }
}

// All trace variants compile for Vulkan and DX11 (DX11 shares t registers
// between textures and buffers, Vulkan does not: an overlap shows only there).
void TestSsrTraceShadersCompile(test::TestContext& ctx)
{
    using engine::renderer::addons::ssr::SsrTraceMode;
    const bool dxc = !FindShaderTool(ShaderTool::Dxc).path.empty();
    using Resources = engine::renderer::addons::ssr::SsrGpuResources;
#if defined(KROM_EXPERIMENT_SSR_BUFFER)
    if (dxc)
    {
        assets::ShaderAsset shader{};
        shader.debugName = "ssr_packed_filter.ps";
        shader.stage = assets::ShaderStage::Fragment;
        shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        shader.entryPoint = "main";
        shader.sourceCode = engine::renderer::addons::ssr::SsrPackedFilterShaderSource();
        assets::CompiledShaderArtifact out{};
        std::string error;
        const bool ok = ShaderCompiler::CompileForTarget(shader, assets::ShaderTargetProfile::Vulkan_SPIRV, out, &error);
        if (!ok)
            std::fprintf(stderr, "test_hiz.cpp: %s: %s\n", shader.debugName.c_str(), error.c_str());
        CHECK(ctx, ok);
    }
#endif
    struct Variant { SsrTraceMode mode; Resources::RayVariant rays; const char* name; int kernel = -1; };
    for (const auto& variant : {
        Variant{SsrTraceMode::RayTraced, Resources::MaterialOnly, "ssr_ray_reset.cs", Resources::RayReset},
        Variant{SsrTraceMode::RayTraced, Resources::MaterialOnly, "ssr_ray_list.cs", Resources::RayList},
        Variant{SsrTraceMode::RayTraced, Resources::MaterialOnly, "reflection.cs", Resources::RayTrace},
        Variant{SsrTraceMode::RayTraced, Resources::Cached, "reflection_cache.cs", Resources::RayTrace},
        Variant{SsrTraceMode::RayTraced, Resources::CachedOpaque, "reflection_cache_opaque.cs", Resources::RayTrace},
        Variant{SsrTraceMode::Linear, Resources::MaterialOnly, "ssr_trace.ps"},
        Variant{SsrTraceMode::HiZ, Resources::MaterialOnly, "ssr_trace_hiz.ps"},
        Variant{SsrTraceMode::RayTraced, Resources::MaterialOnly, "reflection.ps"},
        Variant{SsrTraceMode::RayTraced, Resources::Cached, "reflection_cache.ps"},
        Variant{SsrTraceMode::RayTraced, Resources::CachedOpaque, "reflection_cache_opaque.ps"} })
    {
        assets::ShaderAsset shader{};
        shader.debugName = variant.name;
        shader.stage = variant.kernel < 0 ? assets::ShaderStage::Fragment : assets::ShaderStage::Compute;
        shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        shader.entryPoint = "main";
        shader.sourceCode = variant.kernel < 0
            ? engine::renderer::addons::ssr::SsrTraceShaderSource(variant.mode, variant.rays)
            : engine::renderer::addons::ssr::SsrRayComputeSource(static_cast<Resources::RayKernel>(variant.kernel), variant.rays);
        std::vector<assets::ShaderTargetProfile> targets;
        if (dxc)
            targets.push_back(assets::ShaderTargetProfile::Vulkan_SPIRV);
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
        targets.push_back(assets::ShaderTargetProfile::DirectX11_SM5);
#endif
        for (const assets::ShaderTargetProfile target : targets)
        {
            assets::CompiledShaderArtifact out{};
            std::string error;
            const bool ok = ShaderCompiler::CompileForTarget(shader, target, out, &error);
            if (!ok)
                std::fprintf(stderr, "test_hiz.cpp: %s: %s\n", shader.debugName.c_str(), error.c_str());
            CHECK(ctx, ok);
        }
    }
}

// The ray list only takes views its buffers and packed coordinates can hold.
void TestSsrRayComputeFits(test::TestContext& ctx)
{
    using namespace engine::renderer::addons::ssr;
#if defined(KROM_EXPERIMENT_MIRROR_MOTION)
    engine::renderer::FrameConstants a{};
    a.cameraForward[2] = 1.f;
    auto b = a;
    b.cameraPosition[0] = 0.02f;
    b.projMatrix[8] = 0.001f; // TAA jitter
    CHECK(ctx, SsrMirrorCameraContinuous(a, b));
    b.cameraPosition[0] = 2.f;
    CHECK(ctx, !SsrMirrorCameraContinuous(a, b));
    b = a;
    b.cameraForward[2] = -1.f;
    CHECK(ctx, !SsrMirrorCameraContinuous(a, b));
    b = a;
    b.projMatrix[5] = 0.25f;
    CHECK(ctx, !SsrMirrorCameraContinuous(a, b));
#endif
    const uint64_t minimum = 128ull << 20u;   // Vulkan's guaranteed maxStorageBufferRange
    CHECK(ctx, SsrRayComputeFits(3840u, 2160u, minimum));
    CHECK(ctx, SsrRayComputeFits(4096u, 4096u, minimum));    // exactly 128 MiB
    CHECK(ctx, !SsrRayComputeFits(4097u, 4096u, minimum));
    CHECK(ctx, !SsrRayComputeFits(7680u, 4320u, minimum));
    CHECK(ctx, SsrRayComputeFits(7680u, 4320u, 4ull << 30u));
    CHECK(ctx, SsrRayComputeFits(65536u, 1u, minimum));
    CHECK(ctx, !SsrRayComputeFits(65537u, 1u, minimum));
    CHECK(ctx, !SsrRayComputeFits(1u, 65537u, minimum));
    // Both dimensions of the indirect dispatch stay below the guaranteed 65535.
    const uint64_t groups = 65536ull * 65536ull / 64u;
    CHECK(ctx, kSsrRayGroupsPerRow <= 65535u && 16384ull * 16384ull / 64u / kSsrRayGroupsPerRow <= 65535u);
    CHECK(ctx, groups / kSsrRayGroupsPerRow <= 65535u);
}

// The ray mode asks for the scene BVH with any of its shaders, also while only the
// compute ones exist (Vulkan), and one failed variant does not stop the others.
void TestSsrRayPipelineChoice(test::TestContext& ctx)
{
    using namespace engine::renderer::addons::ssr;
    using Res = SsrGpuResources;
    const auto handle = [](uint32_t i) { return PipelineHandle::Make(i, 1u); };
    Res res{};
    res.settings.traceMode = SsrTraceMode::RayTraced;
    CHECK(ctx, !SsrRaysWanted(res));
    res.pipelineRayTrace[Res::MaterialOnly] = handle(1u);   // compute only
    CHECK(ctx, SsrRaysWanted(res));
    res.settings.traceMode = SsrTraceMode::Linear;
    CHECK(ctx, !SsrRaysWanted(res));
    res.settings.traceMode = SsrTraceMode::RayTraced;
    res.settings.intensity = 0.f;
    CHECK(ctx, !SsrRaysWanted(res));
    res.settings.intensity = 1.f;
    res.settings.enabled = false;
    CHECK(ctx, !SsrRaysWanted(res));
    res.settings.enabled = true;
    res.pipelineRayTrace[Res::MaterialOnly] = {};
    res.pipelineRay[Res::Cached] = handle(2u);              // fragment, material variant failed
    CHECK(ctx, SsrRaysWanted(res));

    // Every combination of failed variants: a view gets a variant that fits it, or none.
    for (uint32_t mask = 0u; mask < 8u; ++mask)
    {
        PipelineHandle p[Res::RayVariantCount]{};
        for (uint32_t i = 0u; i < 3u; ++i)
            if (mask & (1u << i))
                p[i] = handle(i + 1u);
        const bool material = (mask & 1u) != 0u, cached = (mask & 2u) != 0u, opaque = (mask & 4u) != 0u;
        CHECK(ctx, SelectSsrRayPipeline(p, false, true) == (material ? handle(1u) : PipelineHandle{}));
        CHECK(ctx, SelectSsrRayPipeline(p, true, false) == (cached ? handle(2u) : PipelineHandle{}));
        CHECK(ctx, SelectSsrRayPipeline(p, true, true) == (opaque ? handle(3u) : cached ? handle(2u) : PipelineHandle{}));
    }
}

#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
struct SsrFilterCase
{
    static constexpr uint32_t kSize = 9u;
    struct Texel { float v[4]; };
    std::vector<Texel> normal = std::vector<Texel>(kSize * kSize, Texel{});
    std::vector<Texel> reflection = std::vector<Texel>(kSize * kSize, Texel{});
    std::vector<float> depth = std::vector<float>(kSize * kSize, 0.0f);
    // A surface facing the camera, or without a depth of its own (w = 0.625).
    void Set(uint32_t x, uint32_t y, float rawDepth, float r, float g, float roughness = 0.02f)
    {
        const uint32_t i = y * kSize + x;
        normal[i] = { { 1.0f, 1.0f, roughness, 1.0f } };   // octahedral (0, 0, -1)
        reflection[i] = { { r, g, 0.0f, 1.0f } };
        depth[i] = rawDepth;
    }
    void SetMarked(uint32_t x, uint32_t y, float roughness = 0.02f)
    {
        const uint32_t i = y * kSize + x;
        normal[i] = { { 1.0f, 1.0f, roughness, 0.625f } };
        reflection[i] = { { 0.0f, 0.0f, 0.0f, -1.0f } };
        depth[i] = 0.5f;
    }
};

// SsrFilter and SsrComposite on WARP; out: what the composite adds per pixel.
bool RunSsrFilterWarp(test::TestContext& ctx, const SsrFilterCase& c, std::vector<SsrFilterCase::Texel>& out)
{
    using Microsoft::WRL::ComPtr;
    using namespace engine::renderer::addons::ssr;
    constexpr uint32_t n = SsrFilterCase::kSize;
    const auto compile = [&](const std::string& source, assets::ShaderStage stage, const char* name, assets::CompiledShaderArtifact& code)
    {
        assets::ShaderAsset asset{};
        asset.debugName = name;
        asset.stage = stage;
        asset.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        asset.entryPoint = "main";
        asset.sourceCode = source;
        std::string error;
        const bool ok = ShaderCompiler::CompileForTarget(asset, assets::ShaderTargetProfile::DirectX11_SM5, code, &error);
        if (!ok)
            std::fprintf(stderr, "test_hiz.cpp: %s: %s\n", name, error.c_str());
        return ok;
    };
    assets::CompiledShaderArtifact vsCode{}, psCode[2]{};
    bool ok = compile("struct O { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
                      "O main(uint id : SV_VertexID) { O o; o.uv = float2((id << 1) & 2, id & 2);\n"
                      "o.pos = float4(o.uv.x * 2.0f - 1.0f, 1.0f - o.uv.y * 2.0f, 0.0f, 1.0f); return o; }",
                      assets::ShaderStage::Vertex, "ssr_filter_test.vs", vsCode) &&
              compile(SsrFilterShaderSource(false), assets::ShaderStage::Fragment, "ssr_filter.ps", psCode[0]) &&
              compile(SsrFilterShaderSource(true), assets::ShaderStage::Fragment, "ssr_composite.ps", psCode[1]);
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> command;
    ok = ok && SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &command));
    CHECK(ctx, ok);
    if (!ok)
        return false;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps[2];
    ok = SUCCEEDED(device->CreateVertexShader(vsCode.bytecode.data(), vsCode.bytecode.size(), nullptr, &vs));
    for (uint32_t i = 0u; i < 2u; ++i)
        ok = ok && SUCCEEDED(device->CreatePixelShader(psCode[i].bytecode.data(), psCode[i].bytecode.size(), nullptr, &ps[i]));

    // Column-major as the engine: x, y scaled by w; w = distance; depth = near / distance.
    FrameConstants fc{};
    constexpr float kNear = 0.1f;
    fc.viewProjMatrix[0] = fc.viewProjMatrix[5] = 1.0f;
    fc.viewProjMatrix[11] = 1.0f;
    fc.viewProjMatrix[14] = kNear;
    fc.invViewProjMatrix[0] = fc.invViewProjMatrix[5] = 1.0f;
    fc.invViewProjMatrix[14] = 1.0f;
    fc.invViewProjMatrix[11] = 1.0f / kNear;
    fc.cameraForward[2] = 1.0f;
    fc.screenSize[0] = fc.screenSize[1] = static_cast<float>(n);
    fc.screenSize[2] = fc.screenSize[3] = 1.0f / static_cast<float>(n);
    fc.featureParams[7][0] = 60.0f;
    fc.featureParams[7][1] = 0.5f;
    fc.featureParams[7][2] = 0.5f;
    fc.featureParams[7][3] = 1.0f;
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(fc);
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA cbInit{ &fc, 0u, 0u };
    ComPtr<ID3D11Buffer> cb;
    ok = ok && SUCCEEDED(device->CreateBuffer(&bd, &cbInit, &cb));

    struct Image { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11ShaderResourceView> srv; ComPtr<ID3D11RenderTargetView> rtv; };
    const auto image = [&](const void* data, DXGI_FORMAT format, uint32_t texel)
    {
        Image im;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = n;
        td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1u;
        td.Format = format;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (data ? 0u : D3D11_BIND_RENDER_TARGET);
        D3D11_SUBRESOURCE_DATA init{ data, n * texel, 0u };
        ok = ok && SUCCEEDED(device->CreateTexture2D(&td, data ? &init : nullptr, &im.tex)) &&
             SUCCEEDED(device->CreateShaderResourceView(im.tex.Get(), nullptr, &im.srv)) &&
             (data || SUCCEEDED(device->CreateRenderTargetView(im.tex.Get(), nullptr, &im.rtv)));
        return im;
    };
    const std::vector<SsrFilterCase::Texel> ones(n * n, { { 1.0f, 1.0f, 1.0f, 0.0f } }), zeros(n * n, SsrFilterCase::Texel{});
    constexpr DXGI_FORMAT kRgba = DXGI_FORMAT_R32G32B32A32_FLOAT;
    const Image normal = image(c.normal.data(), kRgba, 16u), reflection = image(c.reflection.data(), kRgba, 16u);
    const Image depth = image(c.depth.data(), DXGI_FORMAT_R32_FLOAT, 4u);
    const Image weight = image(ones.data(), kRgba, 16u), light = image(zeros.data(), kRgba, 16u);
    const Image filtered = image(nullptr, kRgba, 16u), result = image(nullptr, kRgba, 16u);
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = sd.Height = n;
    sd.MipLevels = sd.ArraySize = sd.SampleDesc.Count = 1u;
    sd.Format = kRgba;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    ok = ok && SUCCEEDED(device->CreateTexture2D(&sd, nullptr, &staging));
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    ComPtr<ID3D11RasterizerState> raster;
    ok = ok && SUCCEEDED(device->CreateRasterizerState(&rd, &raster));
    CHECK(ctx, ok);
    if (!ok)
        return false;

    const D3D11_VIEWPORT viewport{ 0.f, 0.f, float(n), float(n), 0.f, 1.f };
    command->RSSetViewports(1u, &viewport);
    command->RSSetState(raster.Get());
    command->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    command->VSSetShader(vs.Get(), nullptr, 0u);
    command->PSSetConstantBuffers(0u, 1u, cb.GetAddressOf());
    for (uint32_t pass = 0u; pass < 2u; ++pass)
    {
        ID3D11ShaderResourceView* none[5]{};
        command->PSSetShaderResources(8u, 5u, none);
        const Image& target = pass == 0u ? filtered : result;
        command->OMSetRenderTargets(1u, target.rtv.GetAddressOf(), nullptr);
        ID3D11ShaderResourceView* views[5] = { (pass == 0u ? reflection : filtered).srv.Get(), normal.srv.Get(),
                                               weight.srv.Get(), light.srv.Get(), depth.srv.Get() };
        command->PSSetShaderResources(8u, 5u, views);
        command->PSSetShader(ps[pass].Get(), nullptr, 0u);
        command->Draw(3u, 0u);
    }
    command->CopyResource(staging.Get(), result.tex.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    ok = SUCCEEDED(command->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped));
    CHECK(ctx, ok);
    if (!ok)
        return false;
    out.resize(n * n);
    for (uint32_t y = 0u; y < n; ++y)
        std::memcpy(out.data() + y * n, static_cast<const uint8_t*>(mapped.pData) + size_t(y) * mapped.RowPitch, n * 16u);
    command->Unmap(staging.Get(), 0u);
    return true;
}
#endif

// A pixel whose normal belongs to another MSAA sample than the scene depth shows the
// reflection of one neighbour: whichever side it is on, diagonal ones too, never a
// mix of surfaces far apart and never one that has no reflection.
void TestSsrFilterEdgePixels(test::TestContext& ctx)
{
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    constexpr uint32_t m = 4u, center = m * SsrFilterCase::kSize + m;
    const auto close = [](float a, float b) { return std::abs(a - b) < 1e-3f; };
    std::vector<SsrFilterCase::Texel> out;
    float alone = 0.0f;
    // One neighbour in each of the eight directions, then two pixels away.
    const int dirs[12][2] = { {-1,0},{1,0},{0,-1},{0,1},{-1,-1},{1,-1},{-1,1},{1,1},{-2,0},{2,0},{0,-2},{0,2} };
    for (const auto& d : dirs)
    {
        SsrFilterCase c;
        c.SetMarked(m, m);
        c.Set(uint32_t(int(m) + d[0]), uint32_t(int(m) + d[1]), 0.2f, 0.4f, 0.0f);
        if (!RunSsrFilterWarp(ctx, c, out))
            return;
        const float neighbour = out[size_t((int(m) + d[1]) * int(SsrFilterCase::kSize) + int(m) + d[0])].v[0];
        CHECK(ctx, neighbour > 0.1f && close(out[center].v[0], neighbour));
        alone = neighbour;
    }
    // Two surfaces far apart, any two sides: the nearer one alone.
    for (int a = 0; a < 8; ++a)
        for (int b = 0; b < 8; ++b)
        {
            if (a == b)
                continue;
            SsrFilterCase c;
            c.SetMarked(m, m);
            c.Set(uint32_t(int(m) + dirs[a][0]), uint32_t(int(m) + dirs[a][1]), 0.9f, 0.4f, 0.0f);
            c.Set(uint32_t(int(m) + dirs[b][0]), uint32_t(int(m) + dirs[b][1]), 0.2f, 0.0f, 0.4f);
            if (!RunSsrFilterWarp(ctx, c, out))
                return;
            CHECK(ctx, close(out[center].v[0], alone) && close(out[center].v[1], 0.0f));
        }
    // A neighbour too rough for reflections does not hide the other one.
    SsrFilterCase rough;
    rough.SetMarked(m, m);
    rough.Set(m - 1u, m, 0.2f, 0.4f, 0.0f);
    rough.Set(m + 1u, m, 0.9f, 0.0f, 0.4f, 0.9f);
    if (!RunSsrFilterWarp(ctx, rough, out))
        return;
    CHECK(ctx, close(out[center].v[0], alone) && close(out[center].v[1], 0.0f));
    // Nobody to take it from: nothing is added, the probe reflection stays.
    SsrFilterCase single;
    single.SetMarked(m, m);
    if (RunSsrFilterWarp(ctx, single, out))
        CHECK(ctx, out[center].v[0] == 0.0f && out[center].v[1] == 0.0f);
    // A neighbour under the roughness limit whose reflection has faded out gets no ray:
    // it does not hide the other one either.
    for (const float roughness : { 0.49f, 0.499f, 0.4999f })
    {
        SsrFilterCase faded;
        faded.SetMarked(m, m, 0.4f);
        faded.Set(m - 1u, m, 0.2f, 0.4f, 0.0f, 0.12f);
        faded.Set(m + 1u, m, 0.2f, 0.0f, 0.0f, roughness);
        if (roughness > 0.495f)
            faded.reflection[center + 1u] = {};
        else
            faded.normal[center + 1u] = {};
        if (!RunSsrFilterWarp(ctx, faded, out))
            return;
        CHECK(ctx, out[center].v[0] > 0.1f && out[center].v[0] == out[center - 1u].v[0]);
    }
    // The better match two pixels away wins over a worse one next to it.
    SsrFilterCase better;
    better.SetMarked(m, m, 0.1f);
    better.Set(m + 2u, m, 0.2f, 0.0f, 0.4f, 0.1f);
    better.Set(m - 1u, m, 0.2f, 0.4f, 0.0f, 0.23f);
    if (!RunSsrFilterWarp(ctx, better, out))
        return;
    CHECK(ctx, out[center].v[1] > 0.1f && out[center].v[1] == out[center + 2u].v[1] && out[center].v[0] == out[center + 2u].v[0]);

    // Random neighbourhoods, also at the border: the pixel shows exactly what the
    // neighbour chosen by the rule shows (CPU form of ReflectionSource).
    std::mt19937 rng(20261224u);
    const auto pick = [&](const std::vector<float>& v) { return v[rng() % v.size()]; };
    const std::vector<float> roughness{ 0.02f, 0.1f, 0.13f, 0.23f, 0.4f, 0.47f, 0.499f, 0.6f }, depths{ 0.05f, 0.2f, 0.201f, 0.21f, 0.9f };
    // Octahedral normals about 0, 12, 20 and 50 degrees from (0, 0, -1).
    const std::vector<float> tilt{ 1.0f, 0.83f, 0.74f, 0.45f };
    uint32_t taken = 0u, none = 0u;
    for (uint32_t run = 0u; run < 300u; ++run)
    {
        constexpr int n = int(SsrFilterCase::kSize);
        SsrFilterCase c;
        const uint32_t density = 1u + rng() % 6u;
        for (uint32_t i = 0u; i < uint32_t(n * n); ++i)
        {
            if (rng() % 6u >= density)
                continue;
            if (rng() % 6u == 0u)
                c.SetMarked(i % n, i / n, pick(roughness));
            else
                c.Set(i % n, i / n, rng() % 12u == 0u ? 0.0f : pick(depths), float(rng() % 100u) / 200.0f, float(rng() % 100u) / 200.0f, pick(roughness));
            c.normal[i].v[1] = pick(tilt);
            if (c.depth[i] == 0.0f || c.normal[i].v[2] == 0.499f)
                c.reflection[i] = {};
        }
        const int cx = run % 4u == 0u ? int(rng() % n) : int(m), cy = run % 4u == 0u ? int(rng() % n) : int(m);
        const uint32_t at = uint32_t(cy * n + cx);
        c.SetMarked(uint32_t(cx), uint32_t(cy), pick(roughness));
        c.normal[at].v[1] = pick(tilt);

        const auto decode = [](const SsrFilterCase::Texel& t)
        {
            float x = t.v[0], y = t.v[1];
            const float z = 1.0f - std::abs(x) - std::abs(y);
            if (z < 0.0f)
            {
                const float ox = x;
                x = (1.0f - std::abs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
                y = (1.0f - std::abs(ox)) * (y >= 0.0f ? 1.0f : -1.0f);
            }
            const float len = std::sqrt(x * x + y * y + z * z);
            return std::array<float, 3>{ x / len, y / len, z / len };
        };
        const auto visible = [](float r)
        {
            const float t = std::clamp((r - 0.3f) / 0.2f, 0.0f, 1.0f);
            return r < 0.5f && 1.0f - t * t * (3.0f - 2.0f * t) >= 0.01f;
        };
        struct Candidate { uint32_t i; float cost, depth; int distance; };
        std::vector<Candidate> all;
        const auto center3 = decode(c.normal[at]);
        for (int y = std::max(cy - 2, 0); y <= std::min(cy + 2, n - 1); ++y)
            for (int x = std::max(cx - 2, 0); x <= std::min(cx + 2, n - 1); ++x)
            {
                const uint32_t i = uint32_t(y * n + x);
                const auto& nr = c.normal[i].v;
                const auto d = decode(c.normal[i]);
                const float facing = d[0] * center3[0] + d[1] * center3[1] + d[2] * center3[2];
                if (nr[3] == 1.0f && visible(nr[2]) && c.depth[i] > 0.0f && facing > 0.9f)
                    all.push_back({ i, 4.0f * (1.0f - facing) + std::abs(nr[2] - c.normal[at].v[2]), c.depth[i],
                                    (x - cx) * (x - cx) + (y - cy) * (y - cy) });
            }
        if (!RunSsrFilterWarp(ctx, c, out))
            return;
        const auto& got = out[at].v;
        if (all.empty() || !visible(c.normal[at].v[2]))
        {
            CHECK(ctx, got[0] == 0.0f && got[1] == 0.0f);
            ++none;
            continue;
        }
        float least = 1e9f, nearest = 0.0f;
        for (const auto& a : all)
            least = std::min(least, a.cost);
        std::erase_if(all, [&](const Candidate& a) { return a.cost > least + 0.02f; });
        for (const auto& a : all)
            nearest = std::max(nearest, a.depth);
        std::erase_if(all, [&](const Candidate& a) { return a.depth * 1.02f < nearest; });
        int closest = 99;
        for (const auto& a : all)
            closest = std::min(closest, a.distance);
        // Several can be equally close: one of them.
        CHECK(ctx, std::any_of(all.begin(), all.end(), [&](const Candidate& a)
            { return a.distance == closest && got[0] == out[a.i].v[0] && got[1] == out[a.i].v[1]; }));
        ++taken;
    }
    CHECK(ctx, taken > 150u && none > 10u);

    // Pixels with a depth of their own keep their own reflection, whatever lies next
    // to them (FXC evaluates both sides of &&: the search must not run for them).
    SsrFilterCase own;
    for (uint32_t y = 0u; y < SsrFilterCase::kSize; ++y)
        for (uint32_t x = 0u; x < SsrFilterCase::kSize; ++x)
            own.Set(x, y, ((x + y) & 1u) ? 0.9f : 0.05f, ((x + y) & 1u) ? 0.4f : 0.0f, ((x + y) & 1u) ? 0.0f : 0.4f);
    if (!RunSsrFilterWarp(ctx, own, out))
        return;
    for (uint32_t i = 0u; i < out.size(); ++i)
        CHECK(ctx, (i & 1u) ? out[i].v[0] > 0.1f && out[i].v[1] < 1e-3f : out[i].v[1] > 0.1f && out[i].v[0] < 1e-3f);
#else
    (void)ctx;
#endif
}

// The constructed cases: hit on a flat floor, hit on a wall at the expected
// distance, a ray leaving the screen, and a ray passing behind a thin object
// (no hit on it). Both modes agree in every case.
void TestSsrHiZTraceCases(test::TestContext& ctx)
{
    using engine::renderer::addons::ssr::SsrTraceCpu;
    const uint32_t w = 160u, h = 90u;
    auto run = [&](const std::vector<float>& depth, const SsrRayCpu& ray, float maxDistance, float thickness,
                   engine::renderer::addons::ssr::SsrTraceCpuResult& lin) {
        const HiZLayout layout = ComputeHiZLayout(w, h);
        const std::vector<HiZTexel> pyramid = BuildHiZCpu(depth.data(), w, h, 1u);
        lin = SsrTraceCpu(depth.data(), w, h, nullptr, nullptr, ray.o, ray.r, 96, maxDistance, 0.5f, kSsrNear, thickness);
        const auto hz = SsrTraceCpu(depth.data(), w, h, &layout, &pyramid, ray.o, ray.r, 96, maxDistance, 0.5f,
                                    kSsrNear, thickness);
        CHECK(ctx, hz.hitStep == lin.hitStep);
        CHECK(ctx, hz.frontT == lin.frontT);
        return hz;
    };
    auto stepT = [](int i, float maxDistance) {
        const float f = (float(i) - 1.0f + 0.5f) / 96.0f;
        return std::max(f * f * maxDistance, 1e-3f);
    };
    engine::renderer::addons::ssr::SsrTraceCpuResult lin{};

    // Flat floor 1.5 below the camera, sky above the horizon; a ray falling onto it.
    std::vector<float> floor(size_t(w) * h, 0.0f);
    for (uint32_t y = 0u; y < h; ++y)
    {
        const float ndcY = 1.0f - 2.0f * (float(y) + 0.5f) / float(h);
        for (uint32_t x = 0u; x < w; ++x)
            floor[size_t(y) * w + x] = ndcY < 0.0f ? kSsrNear * -ndcY / 1.5f : 0.0f;
    }
    const SsrRayCpu down{ { 0.0f, -0.5f, kSsrNear, 3.0f }, { 0.0f, -0.3f, 0.0f, 0.95f } };
    run(floor, down, 30.0f, 1.0f, lin);   // grazing: pixel and step size add up
    CHECK(ctx, lin.hitStep > 0);

    // Wall at z = 12 over the whole screen; a ray from z = 2 straight ahead hits it
    // at t = 10, so the hit step is the first one past 10.
    const std::vector<float> wall(size_t(w) * h, kSsrNear / 12.0f);
    const SsrRayCpu ahead{ { 0.2f, 0.1f, kSsrNear, 2.0f }, { 0.0f, 0.0f, 0.0f, 1.0f } };
    const auto wallHit = run(wall, ahead, 30.0f, 0.5f, lin);
    CHECK(ctx, lin.hitStep > 0);
    CHECK(ctx, stepT(lin.hitStep, 30.0f) >= 10.0f);
    CHECK(ctx, stepT(lin.hitStep - 1, 30.0f) < 10.0f);
    CHECK(ctx, wallHit.depthFetches < lin.depthFetches);

    // A ray running sideways out of the sky: no hit, the march stops at the edge.
    const std::vector<float> sky(size_t(w) * h, 0.0f);
    const SsrRayCpu side{ { 0.0f, 0.0f, kSsrNear, 4.0f }, { 1.0f, 0.0f, 0.0f, 0.05f } };
    run(sky, side, 30.0f, 0.3f, lin);
    CHECK(ctx, lin.hitStep < 0);
    CHECK(ctx, lin.depthFetches < 96u);

    // A thin column at z = 5 in front of the sky; the ray at z = 8 passes behind it
    // (deeper than the thickness): no hit on the column.
    std::vector<float> column(size_t(w) * h, 0.0f);
    for (uint32_t y = 0u; y < h; ++y)
        for (uint32_t x = 70u; x < 74u; ++x)
            column[size_t(y) * w + x] = kSsrNear / 5.0f;
    const SsrRayCpu behind{ { -2.0f, 0.0f, kSsrNear, 8.0f }, { 1.0f, 0.0f, 0.0f, 0.0f } };
    run(column, behind, 10.0f, 0.3f, lin);
    CHECK(ctx, lin.hitStep < 0);
    // The same ray with a thick tolerance does hit it (the column is in its path).
    run(column, behind, 10.0f, 5.0f, lin);
    CHECK(ctx, lin.hitStep > 0);

    // Depth difference in view units, not ndc: a wall at 100 m, the ray 10 m
    // behind it (ndc depths differ by only 1e-4). Far beyond thickness + t * 0.02:
    // no hit.
    const std::vector<float> distantWall(size_t(w) * h, kSsrNear / 100.0f);
    const SsrRayCpu deep{ { 0.0f, 0.0f, kSsrNear, 110.0f }, { 0.0f, 0.0f, 0.0f, 1.0f } };
    run(distantWall, deep, 10.0f, 0.3f, lin);
    CHECK(ctx, lin.hitStep < 0);
}

} // namespace

int RunHiZTests()
{
    engine::Debug::MinLevel = engine::LogLevel::Fatal;
    test::TestSuite suite("HiZ");
    suite.Add("Hi-Z layout: mip sizes, offsets, odd sizes", TestHiZLayout)
         .Add("Hi-Z CPU reference against brute force (odd sizes, MSAA)", TestHiZCpuReference)
         .Add("Hi-Z shaders compile for Vulkan", TestHiZShadersCompileVulkan)
         .Add("Hi-Z build on WARP (DX11) equals the CPU reference", TestHiZBuildOnWarp)
         .Add("SSR Hi-Z trace equals the linear march with the same steps", TestSsrHiZTraceMatchesLinear)
         .Add("SSR Hi-Z trace skips open space, loop bound holds", TestSsrHiZTraceOpenSpace)
         .Add("SSR Hi-Z trace: floor, wall, screen edge, behind a thin object", TestSsrHiZTraceCases)
         .Add("SSR trace shaders compile (Vulkan, DX11)", TestSsrTraceShadersCompile)
         .Add("SSR ray compute limits", TestSsrRayComputeFits)
         .Add("SSR ray pipelines: BVH request, failed variants", TestSsrRayPipelineChoice)
         .Add("SSR filter: edge pixels take one neighbour", TestSsrFilterEdgePixels);
    return suite.Run();
}
