// GPU-driven drawing: indirect draws with arguments written by a compute shader
// (WARP, DX11) against the direct draw; the Vulkan form of the shader compiles.
// Occlusion culling of instances and of meshlets against their CPU references.
#include "TestFramework.hpp"
#include "addons/forward/GpuOcclusion.hpp"
#include "addons/forward/MeshletCull.hpp"
#include "addons/forward/MeshletDraw.hpp"
#include "addons/vulkan/VulkanMeshShader.hpp"
#include "addons/hiz/HiZ.hpp"
#include "addons/null/NullDevice.hpp"
#include "assets/AssetRegistry.hpp"
#include "assets/MeshletBuilder.hpp"
#include "core/Debug.hpp"
#include "renderer/RendererTypes.hpp"
#include "renderer/ShaderBindingModel.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "renderer/ShaderToolPaths.hpp"

#include <algorithm>
#include <atomic>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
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

// ─── Occlusion culling: CPU reference of the box test, slots ─────────────────

using engine::renderer::addons::forward::GpuCullBoxVisibleCpu;
using engine::renderer::addons::forward::GpuCullSlotMap;
namespace hiz = engine::renderer::addons::hiz;

// Camera at the origin looking along +z, reversed depth: clip = (x, y, n, z),
// ndc depth n / z (1 at the near plane, towards 0 far away). Memory layout as
// FrameConstants (column-major, mul(viewProj, p) in the shaders).
constexpr float kNear = 0.5f;
void MakeViewProj(float out[16])
{
    std::memset(out, 0, 16u * sizeof(float));
    out[0] = 1.0f;          // x
    out[5] = 1.0f;          // y
    out[3 * 4 + 2] = kNear; // z row gets n * w
    out[2 * 4 + 3] = 1.0f;  // w = z
}

struct DepthImage
{
    uint32_t w = 0u, h = 0u;
    std::vector<float> depth;   // reversed: larger = nearer, 0 = sky
    hiz::HiZLayout layout;
    std::vector<hiz::HiZTexel> pyramid;
    void Build()
    {
        layout = hiz::ComputeHiZLayout(w, h);
        pyramid = hiz::BuildHiZCpu(depth.data(), w, h, 1u);
    }
};

DepthImage Flat(uint32_t w, uint32_t h, float d)
{
    DepthImage img;
    img.w = w;
    img.h = h;
    img.depth.assign(static_cast<size_t>(w) * h, d);
    img.Build();
    return img;
}

bool Visible(const DepthImage& img, float cx, float cy, float cz, float ex, float ey, float ez)
{
    float vp[16];
    MakeViewProj(vp);
    const float c[3] = { cx, cy, cz };
    const float e[3] = { ex, ey, ez };
    return GpuCullBoxVisibleCpu(c, e, vp, img.layout, img.pyramid, static_cast<float>(img.w),
                                static_cast<float>(img.h));
}

void TestCullFullyOccluded(test::TestContext& ctx)
{
    // A wall at z = 2 (depth n / 2 = 0.25) over the whole screen.
    const DepthImage img = Flat(64u, 48u, kNear / 2.0f);
    CHECK(ctx, !Visible(img, 0.0f, 0.0f, 10.0f, 1.0f, 1.0f, 1.0f));   // behind it
    CHECK(ctx, Visible(img, 0.0f, 0.0f, 1.5f, 0.2f, 0.2f, 0.2f));     // in front of it
    // Touching the wall (nearest corner exactly on it) counts as visible.
    CHECK(ctx, Visible(img, 0.0f, 0.0f, 2.5f, 0.2f, 0.2f, 0.5f));
    // Sky everywhere: nothing is occluded.
    const DepthImage sky = Flat(64u, 48u, 0.0f);
    CHECK(ctx, Visible(sky, 0.0f, 0.0f, 100.0f, 1.0f, 1.0f, 1.0f));
}

void TestCullPartlyVisible(test::TestContext& ctx)
{
    // Left half covered by a wall at z = 2, right half sky.
    DepthImage img = Flat(64u, 48u, kNear / 2.0f);
    for (uint32_t y = 0u; y < img.h; ++y)
        for (uint32_t x = img.w / 2u; x < img.w; ++x)
            img.depth[y * img.w + x] = 0.0f;
    img.Build();
    // ndc x = cx / cz: a box at z = 10 spanning ndc -0.2 .. 0.2 reaches the sky half.
    CHECK(ctx, Visible(img, 0.0f, 0.0f, 10.0f, 2.0f, 1.0f, 0.5f));
    // Fully inside the left half (ndc -0.8 .. -0.4) it is hidden.
    CHECK(ctx, !Visible(img, -6.0f, 0.0f, 10.0f, 2.0f, 1.0f, 0.5f));
    // A one-pixel hole in the wall in front of a small box: visible.
    DepthImage hole = Flat(64u, 48u, kNear / 2.0f);
    hole.depth[24u * 64u + 32u] = 0.0f;   // pixel at uv (0.5, 0.5)
    hole.Build();
    CHECK(ctx, Visible(hole, 0.0f, 0.0f, 10.0f, 0.1f, 0.1f, 0.1f));
}

void TestCullPyramidEdge(test::TestContext& ctx)
{
    // Odd size (mips with a lone last column / row) and boxes at the screen edges.
    DepthImage img = Flat(33u, 17u, kNear / 2.0f);
    img.depth[16u * 33u + 32u] = 0.0f;   // bottom-right pixel open
    img.Build();
    // Box covering the bottom-right corner, partly off screen: sees the open pixel.
    CHECK(ctx, Visible(img, 9.5f, -9.5f, 10.0f, 1.0f, 1.0f, 0.5f));
    // The same box at the top-left corner (closed): hidden.
    CHECK(ctx, !Visible(img, -9.5f, 9.5f, 10.0f, 1.0f, 1.0f, 0.5f));
    // Fully off screen: hidden (frustum), on sky as well.
    const DepthImage sky = Flat(33u, 17u, 0.0f);
    CHECK(ctx, !Visible(sky, 30.0f, 0.0f, 10.0f, 1.0f, 1.0f, 1.0f));
    // A box larger than the screen uses the top mip and sees the open pixel.
    CHECK(ctx, Visible(img, 0.0f, 0.0f, 10.0f, 40.0f, 40.0f, 0.5f));
}

void TestCullNearPlane(test::TestContext& ctx)
{
    const DepthImage img = Flat(64u, 48u, 0.9f);   // everything right in front
    // Box around the camera (corners behind it, w <= 0): visible.
    CHECK(ctx, Visible(img, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f));
    // Box between camera and near plane (ndc depth > 1): visible.
    CHECK(ctx, Visible(img, 0.0f, 0.0f, 0.3f, 0.05f, 0.05f, 0.05f));
    // Box far behind the near wall: hidden.
    CHECK(ctx, !Visible(img, 0.0f, 0.0f, 5.0f, 0.5f, 0.5f, 0.5f));
}

// Hidden must be conservative: every depth pixel the box's screen rectangle
// touches is nearer than the box's nearest point.
void TestCullConservativeRandom(test::TestContext& ctx)
{
    std::mt19937 rng(1234u);
    std::uniform_real_distribution<float> u01(0.0f, 1.0f);
    float vp[16];
    MakeViewProj(vp);
    uint32_t hidden = 0u, wrong = 0u;
    for (uint32_t scene = 0u; scene < 20u; ++scene)
    {
        DepthImage img;
        img.w = 20u + static_cast<uint32_t>(u01(rng) * 60.0f);
        img.h = 10u + static_cast<uint32_t>(u01(rng) * 40.0f);
        img.depth.resize(static_cast<size_t>(img.w) * img.h);
        // Blocks of random depth (some sky).
        for (uint32_t y = 0u; y < img.h; ++y)
            for (uint32_t x = 0u; x < img.w; ++x)
            {
                const uint32_t bx = x / 7u, by = y / 5u;
                const float r = std::fmod(static_cast<float>(bx * 7919u + by * 104729u + scene * 31u) * 0.618f, 1.0f);
                img.depth[y * img.w + x] = r < 0.1f ? 0.0f : 0.05f + r * 0.4f;
            }
        img.Build();
        for (uint32_t i = 0u; i < 200u; ++i)
        {
            const float c[3] = { (u01(rng) - 0.5f) * 12.0f, (u01(rng) - 0.5f) * 12.0f, 1.0f + u01(rng) * 20.0f };
            const float e[3] = { 0.05f + u01(rng) * 2.0f, 0.05f + u01(rng) * 2.0f, 0.05f + u01(rng) * 2.0f };
            if (GpuCullBoxVisibleCpu(c, e, vp, img.layout, img.pyramid, static_cast<float>(img.w),
                                     static_cast<float>(img.h)))
                continue;
            ++hidden;
            // Brute force over the rectangle.
            float lo[2] = { 1e30f, 1e30f }, hi[2] = { -1e30f, -1e30f }, nearest = 0.0f;
            bool behind = false;
            for (uint32_t k = 0u; k < 8u; ++k)
            {
                const float x = c[0] + e[0] * ((k & 1u) ? 1.0f : -1.0f);
                const float y = c[1] + e[1] * ((k & 2u) ? 1.0f : -1.0f);
                const float z = c[2] + e[2] * ((k & 4u) ? 1.0f : -1.0f);
                if (z <= 1e-5f) { behind = true; break; }
                const float uvx = x / z * 0.5f + 0.5f, uvy = 0.5f - y / z * 0.5f;
                lo[0] = std::min(lo[0], uvx); lo[1] = std::min(lo[1], uvy);
                hi[0] = std::max(hi[0], uvx); hi[1] = std::max(hi[1], uvy);
                nearest = std::max(nearest, kNear / z);
            }
            if (behind) { ++wrong; continue; }
            if (hi[0] < 0.0f || hi[1] < 0.0f || lo[0] > 1.0f || lo[1] > 1.0f)
                continue;   // off screen
            const auto px = [](float v, uint32_t n) {
                return static_cast<uint32_t>(std::clamp(v * static_cast<float>(n), 0.0f, static_cast<float>(n) - 1.0f));
            };
            for (uint32_t y = px(lo[1], img.h); y <= px(hi[1], img.h); ++y)
                for (uint32_t x = px(lo[0], img.w); x <= px(hi[0], img.w); ++x)
                    if (img.depth[y * img.w + x] <= nearest)
                        ++wrong;
        }
    }
    CHECK(ctx, hidden > 100u);   // the test exercises the hidden case
    CHECK_EQ(ctx, wrong, 0u);
}

void TestCullSlotMapping(test::TestContext& ctx)
{
    GpuCullSlotMap map;
    bool isNew = false;
    const uint32_t a = map.Acquire(100u, 1u, isNew);
    CHECK(ctx, isNew);
    const uint32_t b = map.Acquire(200u, 1u, isNew);
    CHECK(ctx, isNew);
    CHECK(ctx, a != b);
    // Next frame in another order, one new key: the old keys keep their slots.
    const uint32_t c = map.Acquire(300u, 2u, isNew);
    CHECK(ctx, isNew);
    CHECK_EQ(ctx, map.Acquire(200u, 2u, isNew), b);
    CHECK(ctx, !isNew);
    CHECK_EQ(ctx, map.Acquire(100u, 2u, isNew), a);
    CHECK(ctx, !isNew);
    CHECK(ctx, c != a && c != b);
    // A key unseen for kStaleFrames frames is freed and its slot reused.
    const uint64_t later = 2u + GpuCullSlotMap::kStaleFrames + 1u;
    (void)map.Acquire(100u, later, isNew);
    (void)map.Acquire(300u, later, isNew);
    map.Evict(later);
    CHECK_EQ(ctx, map.Size(), size_t(2u));
    const uint32_t d = map.Acquire(400u, later, isNew);
    CHECK(ctx, isNew);
    CHECK_EQ(ctx, d, b);   // slot of the evicted key 200
    CHECK_EQ(ctx, map.Capacity(), 3u);
    // Key of entity and submesh: different submeshes of one entity differ.
    const EntityID e{ 7u };
    CHECK(ctx, engine::renderer::addons::forward::GpuCullKey(e, 0u) !=
               engine::renderer::addons::forward::GpuCullKey(e, 1u));
}

void TestCullBufferBytes(test::TestContext& ctx)
{
    using engine::renderer::addons::forward::GpuCullBufferBytes;
    // 48-byte instances: 256 is no multiple of 48, so the minimum rounds up.
    CHECK_EQ(ctx, GpuCullBufferBytes(10u, 48u), uint64_t(288u));
    CHECK_EQ(ctx, GpuCullBufferBytes(48u * 7u, 48u), uint64_t(48u * 7u));
    CHECK_EQ(ctx, GpuCullBufferBytes(48u * 7u + 1u, 48u), uint64_t(48u * 8u));
    CHECK_EQ(ctx, GpuCullBufferBytes(4u, 4u), uint64_t(256u));
    CHECK_EQ(ctx, GpuCullBufferBytes(4u, 0u), uint64_t(256u));
    for (uint32_t stride : { 4u, 12u, 20u, 48u, 80u })
        for (uint64_t size : { 1ull, 255ull, 256ull, 1000ull, 4097ull })
        {
            const uint64_t bytes = GpuCullBufferBytes(size, stride);
            CHECK(ctx, bytes >= size && bytes >= 256u && bytes % stride == 0u && bytes - std::max<uint64_t>(size, 256u) < stride);
        }
}

void TestCullFreezeDecision(test::TestContext& ctx)
{
    using engine::renderer::addons::forward::GpuCullDecideFreeze;
    // Freeze turned on before any update: one update first, then frozen.
    auto f = GpuCullDecideFreeze(true, false, false, true);
    CHECK(ctx, !f.freeze && f.runUpdate && f.frozenValid);
    f = GpuCullDecideFreeze(true, false, f.frozenValid, true);
    CHECK(ctx, f.freeze && !f.runUpdate && f.frozenValid);
    // Freeze with nothing to update from (first frame): not frozen, no state kept.
    f = GpuCullDecideFreeze(true, false, false, false);
    CHECK(ctx, !f.freeze && !f.runUpdate && !f.frozenValid);
    // Reset while frozen: unfrozen this frame, and the kept state is gone.
    f = GpuCullDecideFreeze(true, true, true, true);
    CHECK(ctx, !f.freeze && !f.runUpdate && !f.frozenValid);
    f = GpuCullDecideFreeze(true, false, f.frozenValid, true);
    CHECK(ctx, !f.freeze && f.runUpdate && f.frozenValid);
    // Freeze off: always the normal update; the state is dropped.
    f = GpuCullDecideFreeze(false, false, true, true);
    CHECK(ctx, !f.freeze && f.runUpdate && !f.frozenValid);
}

void TestCullShadersCompile(test::TestContext& ctx)
{
    const bool dxc = !FindShaderTool(ShaderTool::Dxc).path.empty();
    for (const char* define : { "KROM_CULL_INIT", "KROM_CULL_UPDATE", "KROM_CULL_PHASE1", "KROM_CULL_PHASE2",
                                "KROM_CULL_MERGE" })
    {
        const std::string source = std::string("#define ") + define + " 1\n#include \"gpu_cull.hlsl\"\n";
        assets::CompiledShaderArtifact cs{};
        if (dxc)
            CHECK(ctx, Compile(source.c_str(), assets::ShaderStage::Compute, assets::ShaderTargetProfile::Vulkan_SPIRV,
                               cs, define));
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
        assets::CompiledShaderArtifact dx{};
        CHECK(ctx, Compile(source.c_str(), assets::ShaderStage::Compute, assets::ShaderTargetProfile::DirectX11_SM5,
                           dx, define));
#endif
    }
    if (!dxc)
        std::fprintf(stdout, "  # test_gpu_draw.cpp: dxc.exe not found, Vulkan compile of the culling shaders skipped\n");
}

// ─── Meshlet culling: CPU reference, ranges, the kernels on WARP ─────────────

namespace mc = engine::renderer::addons::forward;

void IdentityMatrix(float m[16])
{
    std::memset(m, 0, 16u * sizeof(float));
    m[0] = m[5] = m[10] = m[15] = 1.0f;
}

// Element (row r, column c) in the FrameConstants layout.
float& MatAt(float m[16], uint32_t r, uint32_t c)
{
    return m[c * 4u + r];
}

// UV sphere around center, front faces counter-clockwise seen from outside
// (right-handed), with meshlets.
assets::SubMeshData MakeMeshletSphere(uint32_t rings, uint32_t segments, float radius, const float center[3])
{
    assets::SubMeshData sub;
    for (uint32_t r = 0u; r <= rings; ++r)
    {
        const float theta = 3.14159265f * static_cast<float>(r) / static_cast<float>(rings);
        for (uint32_t s = 0u; s <= segments; ++s)
        {
            const float phi = 6.2831853f * static_cast<float>(s) / static_cast<float>(segments);
            sub.positions.push_back(center[0] + radius * std::sin(theta) * std::cos(phi));
            sub.positions.push_back(center[1] + radius * std::cos(theta));
            sub.positions.push_back(center[2] + radius * std::sin(theta) * std::sin(phi));
        }
    }
    const auto pos = [&](uint32_t i, uint32_t k) { return sub.positions[i * 3u + k]; };
    for (uint32_t r = 0u; r < rings; ++r)
        for (uint32_t s = 0u; s < segments; ++s)
        {
            const uint32_t i0 = r * (segments + 1u) + s, i1 = i0 + 1u, i2 = i0 + segments + 1u, i3 = i2 + 1u;
            const std::array<std::array<uint32_t, 3>, 2> quad = { { { i0, i1, i3 }, { i0, i3, i2 } } };
            for (const std::array<uint32_t, 3>& t : quad)
            {
                float e1[3], e2[3], c[3];
                for (uint32_t k = 0u; k < 3u; ++k)
                {
                    e1[k] = pos(t[1], k) - pos(t[0], k);
                    e2[k] = pos(t[2], k) - pos(t[0], k);
                    c[k] = (pos(t[0], k) + pos(t[1], k) + pos(t[2], k)) / 3.0f - center[k];
                }
                const float n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                                     e1[0] * e2[1] - e1[1] * e2[0] };
                if (n[0] * n[0] + n[1] * n[1] + n[2] * n[2] < 1e-12f)
                    continue;   // pole: degenerate
                const bool outward = n[0] * c[0] + n[1] * c[1] + n[2] * c[2] > 0.0f;
                sub.indices.insert(sub.indices.end(), { t[0], outward ? t[1] : t[2], outward ? t[2] : t[1] });
            }
        }
    assets::EnsureMeshlets(sub);
    return sub;
}

std::array<uint32_t, 3> MeshletTriangle(const assets::SubMeshMeshlets& m, const assets::Meshlet& meshlet, uint32_t t)
{
    std::array<uint32_t, 3> tri{};
    for (uint32_t k = 0u; k < 3u; ++k)
        tri[k] = m.meshletVertices[meshlet.vertexOffset + m.meshletTriangles[meshlet.triangleOffset + t * 3u + k]];
    return tri;
}

mc::MeshletCullView CullView(const float viewProj[16])
{
    mc::MeshletCullView view{};
    view.viewProj = viewProj;
    mc::MeshletFrustumPlanes(viewProj, view.planes);
    return view;   // camera at the origin (MakeViewProj)
}

float PlaneDistance(const float plane[4], const float* p)
{
    return plane[0] * p[0] + plane[1] * p[1] + plane[2] * p[2] + plane[3];
}

void TestMeshletFrustumPlanes(test::TestContext& ctx)
{
    float vp[16];
    MakeViewProj(vp);
    float planes[6][4];
    mc::MeshletFrustumPlanes(vp, planes);
    const auto inside = [&](float x, float y, float z) {
        const float p[3] = { x, y, z };
        for (const auto& plane : planes)
            if (PlaneDistance(plane, p) < 0.0f)
                return false;
        return true;
    };
    CHECK(ctx, inside(0.0f, 0.0f, 5.0f));
    CHECK(ctx, inside(4.9f, -4.9f, 5.0f));
    CHECK(ctx, !inside(5.1f, 0.0f, 5.0f));
    CHECK(ctx, !inside(0.0f, 5.1f, 5.0f));
    CHECK(ctx, !inside(0.0f, 0.0f, -5.0f));     // behind the camera
    CHECK(ctx, !inside(0.0f, 0.0f, 0.4f));      // in front of the near plane (0.5)
    CHECK(ctx, inside(0.0f, 0.0f, 1e6f));       // infinite far plane: degenerate, culls nothing
    // Every plane is normalized (or the "always inside" plane).
    for (const auto& plane : planes)
    {
        const float len = std::sqrt(plane[0] * plane[0] + plane[1] * plane[1] + plane[2] * plane[2]);
        CHECK(ctx, std::fabs(len - 1.0f) < 1e-4f || (len == 0.0f && plane[3] == 1.0f));
    }
}

void TestMeshletConeRules(test::TestContext& ctx)
{
    float world[16];
    IdentityMatrix(world);
    RasterizerState r{};
    CHECK(ctx, mc::MeshletConeAllowed(world, r));
    RasterizerState none = r;
    none.cullMode = CullMode::None;      // double-sided material
    CHECK(ctx, !mc::MeshletConeAllowed(world, none));
    RasterizerState front = r;
    front.cullMode = CullMode::Front;
    CHECK(ctx, !mc::MeshletConeAllowed(world, front));
    RasterizerState cw = r;
    cw.frontFace = WindingOrder::CW;
    CHECK(ctx, !mc::MeshletConeAllowed(world, cw));
    RasterizerState wire = r;
    wire.fillMode = FillMode::Wireframe;
    CHECK(ctx, !mc::MeshletConeAllowed(world, wire));

    float mirrored[16];
    IdentityMatrix(mirrored);
    MatAt(mirrored, 0u, 0u) = -1.0f;
    CHECK(ctx, !mc::MeshletConeAllowed(mirrored, r));
    // Non-uniform scale and shear: allowed, the test runs in object space.
    float stretched[16];
    IdentityMatrix(stretched);
    MatAt(stretched, 0u, 0u) = 2.0f;
    CHECK(ctx, mc::MeshletConeAllowed(stretched, r));
    float sheared[16];
    IdentityMatrix(sheared);
    MatAt(sheared, 0u, 1u) = 3.0f;   // x += 3 y
    CHECK(ctx, mc::MeshletConeAllowed(sheared, r));
    // The radius bound covers the largest stretch of the shear, (3 + sqrt(13)) / 2
    // = 3.30 for [[1 3][0 1]], more than its longest axis (sqrt(10) = 3.16).
    CHECK(ctx, mc::MeshletMaxAxisScale(sheared) >= 3.3027f);
    // Degenerate (flattened) matrix: no cone test.
    float flat[16];
    IdentityMatrix(flat);
    MatAt(flat, 2u, 2u) = 0.0f;
    CHECK(ctx, !mc::MeshletConeAllowed(flat, r));
    // Axes 1:1,000,000 (review counterexample): float loses the camera, no cone test.
    float thin[16];
    IdentityMatrix(thin);
    MatAt(thin, 0u, 0u) = 8e-7f;  MatAt(thin, 0u, 2u) = 0.6f;
    MatAt(thin, 2u, 0u) = -6e-7f; MatAt(thin, 2u, 2u) = 0.8f;
    CHECK(ctx, !mc::MeshletConeAllowed(thin, r));
    // Axes 1:10,000 still on, and the camera in object space is exact: the camera
    // at (0.6, 0, 0.8) is the local point (0, 0, 1).
    float narrow[16];
    IdentityMatrix(narrow);
    MatAt(narrow, 0u, 0u) = 8e-5f;  MatAt(narrow, 0u, 2u) = 0.6f;
    MatAt(narrow, 2u, 0u) = -6e-5f; MatAt(narrow, 2u, 2u) = 0.8f;
    CHECK(ctx, mc::MeshletConeAllowed(narrow, r));
    {
        mc::MeshletCullView view{};
        view.cameraPosition[0] = 0.6f;
        view.cameraPosition[2] = 0.8f;
        float local[4]{};
        CHECK(ctx, mc::MeshletLocalCamera(narrow, view, local));
        CHECK(ctx, std::fabs(local[0]) < 1e-3f);
        CHECK(ctx, std::fabs(local[1]) < 1e-6f);
        CHECK(ctx, std::fabs(local[2] - 1.0f) < 1e-6f);
        CHECK_EQ(ctx, local[3], 1.0f);
    }
    // Rotation about y with uniform scale 2 and a translation: allowed.
    float rotated[16];
    IdentityMatrix(rotated);
    const float c = std::cos(0.7f) * 2.0f, s = std::sin(0.7f) * 2.0f;
    MatAt(rotated, 0u, 0u) = c;
    MatAt(rotated, 0u, 2u) = s;
    MatAt(rotated, 1u, 1u) = 2.0f;
    MatAt(rotated, 2u, 0u) = -s;
    MatAt(rotated, 2u, 2u) = c;
    MatAt(rotated, 0u, 3u) = 3.0f;
    CHECK(ctx, mc::MeshletConeAllowed(rotated, r));
    CHECK(ctx, std::fabs(mc::MeshletMaxAxisScale(rotated) - 2.0f) < 1e-5f);
    float scaled[16];
    IdentityMatrix(scaled);
    MatAt(scaled, 0u, 0u) = 2.0f;
    MatAt(scaled, 2u, 2u) = 3.0f;
    CHECK(ctx, std::fabs(mc::MeshletMaxAxisScale(scaled) - 3.0f) < 1e-6f);

    // cutoff 1: never culled by the cone, not even with the view along the axis.
    float vp[16];
    MakeViewProj(vp);
    const mc::MeshletCullView view = CullView(vp);
    const assets::Meshlet m{ 0u, 0u, 3u, 1u };
    assets::MeshletBounds b{};
    b.center[2] = 5.0f;
    b.radius = 0.5f;
    b.coneApex[2] = 5.0f;
    b.coneAxis[2] = 1.0f;   // facing straight away from the camera
    b.coneCutoff = 1.0f;
    CHECK(ctx, mc::MeshletCullCpu(m, b, world, 1.0f, true, view) == mc::MeshletCullResult::Visible);
    b.coneCutoff = 0.99f;
    CHECK(ctx, mc::MeshletCullCpu(m, b, world, 1.0f, true, view) == mc::MeshletCullResult::Cone);
    CHECK(ctx, mc::MeshletCullCpu(m, b, world, 1.0f, false, view) == mc::MeshletCullResult::Visible);
    // Facing the camera: visible.
    b.coneAxis[2] = -1.0f;
    CHECK(ctx, mc::MeshletCullCpu(m, b, world, 1.0f, true, view) == mc::MeshletCullResult::Visible);
    // No cone (axis 0, as the builder writes it): never culled.
    b.coneAxis[2] = 0.0f;
    b.coneCutoff = 0.0f;
    CHECK(ctx, mc::MeshletCullCpu(m, b, world, 1.0f, true, view) == mc::MeshletCullResult::Visible);
    // A meshlet without triangles is never drawn.
    const assets::Meshlet empty{};
    CHECK(ctx, mc::MeshletCullCpu(empty, b, world, 1.0f, true, view) == mc::MeshletCullResult::Empty);
}

// Orthographic view along +z: x, y in [-6, 6], z in [0, 20] (reversed depth).
void MakeOrthoViewProj(float out[16])
{
    std::memset(out, 0, 16u * sizeof(float));
    out[0] = 1.0f / 6.0f;           // x
    out[5] = 1.0f / 6.0f;           // y
    out[2 * 4 + 2] = -1.0f / 20.0f; // z = 1 - z / 20
    out[3 * 4 + 2] = 1.0f;
    out[3 * 4 + 3] = 1.0f;          // w = 1
}

void TestMeshletProjection(test::TestContext& ctx)
{
    float vp[16], dir[3];
    MakeViewProj(vp);
    const float forward[3] = { 0.0f, 0.0f, 1.0f };
    CHECK(ctx, mc::MeshletClassifyProjection(vp, forward, dir) == mc::MeshletProjection::Perspective);
    float ortho[16];
    MakeOrthoViewProj(ortho);
    CHECK(ctx, mc::MeshletClassifyProjection(ortho, forward, dir) == mc::MeshletProjection::Orthographic);
    CHECK(ctx, std::fabs(dir[2] - 1.0f) < 1e-5f && std::fabs(dir[0]) < 1e-6f && std::fabs(dir[1]) < 1e-6f);
    // forward only picks the sign; one across the rays is no orthographic view.
    const float sideways[3] = { 1.0f, 0.0f, 0.0f };
    CHECK(ctx, mc::MeshletClassifyProjection(ortho, sideways, dir) == mc::MeshletProjection::Unknown);
    CHECK(ctx, mc::MeshletClassifyProjection(ortho, nullptr, dir) == mc::MeshletProjection::Unknown);
    float zero[16] = {};
    CHECK(ctx, mc::MeshletClassifyProjection(zero, forward, dir) == mc::MeshletProjection::Unknown);

    // Review case: off to the side of an orthographic camera at the origin the ray
    // runs along +z, not from the camera position to the meshlet; the cone faces
    // the camera there (dot -0.71) though apex - position gives +0.32.
    float world[16];
    IdentityMatrix(world);
    const assets::Meshlet m{ 0u, 0u, 3u, 1u };
    assets::MeshletBounds b{};
    b.center[0] = b.coneApex[0] = 4.0f;
    b.center[2] = b.coneApex[2] = 2.0f;
    b.radius = 0.5f;
    b.coneAxis[0] = 0.70710678f;
    b.coneAxis[2] = -0.70710678f;
    b.coneCutoff = 0.0f;
    mc::MeshletCullView view = CullView(ortho);
    view.projection = mc::MeshletClassifyProjection(ortho, forward, view.viewDirection);
    CHECK(ctx, mc::MeshletCullCpu(m, b, world, 1.0f, true, view) == mc::MeshletCullResult::Visible);
    view.projection = mc::MeshletProjection::Perspective;   // what the old test did
    CHECK(ctx, mc::MeshletCullCpu(m, b, world, 1.0f, true, view) == mc::MeshletCullResult::Cone);
    // Pointing along the rays it is culled in the orthographic view, too.
    b.coneAxis[0] = 0.0f;
    b.coneAxis[2] = 1.0f;
    b.coneCutoff = 0.5f;
    view.projection = mc::MeshletProjection::Orthographic;
    CHECK(ctx, mc::MeshletCullCpu(m, b, world, 1.0f, true, view) == mc::MeshletCullResult::Cone);
    view.projection = mc::MeshletProjection::Unknown;
    CHECK(ctx, mc::MeshletCullCpu(m, b, world, 1.0f, true, view) == mc::MeshletCullResult::Visible);
}

// Against the triangles: a meshlet culled by the cone has only back faces, one
// culled by the frustum only triangles outside one plane; so every front face in
// the frustum is in a visible meshlet. World matrices: plain, mirrored (cone off by
// rule), sphere partly outside, non-uniform scale (also barely, 1.0009), shear with
// rotation; perspective and orthographic views, the camera also off the center.
void TestMeshletCullConservative(test::TestContext& ctx)
{
    float vp[16], ortho[16];
    MakeViewProj(vp);
    MakeOrthoViewProj(ortho);
    const RasterizerState raster{};
    const float forward[3] = { 0.0f, 0.0f, 1.0f };
    for (int variant = 0; variant < 8; ++variant)
    {
        const bool orthographic = variant >= 6;
        mc::MeshletCullView view = CullView(orthographic ? ortho : vp);
        view.projection = mc::MeshletClassifyProjection(orthographic ? ortho : vp, forward, view.viewDirection);
        const float center[3] = { variant == 2 ? 3.5f : 0.0f, 0.0f, 0.0f };
        const assets::SubMeshData sphere = MakeMeshletSphere(48u, 96u, 1.0f, center);
        const assets::SubMeshMeshlets& ml = sphere.meshlets;
        CHECK(ctx, !ml.Empty());
        float world[16];
        IdentityMatrix(world);
        MatAt(world, 2u, 3u) = 4.0f;              // 4 in front of the camera
        if (variant == 1)
            MatAt(world, 0u, 0u) = -1.0f;         // mirrored
        if (variant == 3 || variant == 7)
        {
            MatAt(world, 0u, 0u) = 2.0f;          // ellipsoid
            MatAt(world, 1u, 1u) = 0.5f;
            MatAt(world, 0u, 3u) = 1.5f;          // off the center: oblique rays
        }
        if (variant == 4)
            MatAt(world, 0u, 0u) = 1.0009f;       // barely non-uniform
        if (variant == 5 || variant == 6)
        {
            const float c = std::cos(0.6f), s = std::sin(0.6f);
            MatAt(world, 0u, 0u) = c;
            MatAt(world, 0u, 1u) = 1.5f * c - s;  // shear x += 1.5 y, then rotate about z
            MatAt(world, 1u, 0u) = s;
            MatAt(world, 1u, 1u) = 1.5f * s + c;
            MatAt(world, 0u, 3u) = -2.0f;
        }
        const bool coneAllowed = mc::MeshletConeAllowed(world, raster);
        CHECK(ctx, coneAllowed == (variant != 1));
        const float scale = mc::MeshletMaxAxisScale(world);
        uint32_t counts[5] = {};
        bool conservative = true;
        for (size_t i = 0u; i < ml.meshlets.size(); ++i)
        {
            const assets::Meshlet& m = ml.meshlets[i];
            const mc::MeshletCullResult result = mc::MeshletCullCpu(m, ml.bounds[i], world, scale, coneAllowed, view);
            ++counts[static_cast<uint32_t>(result)];
            if (result == mc::MeshletCullResult::Visible)
                continue;
            for (uint32_t t = 0u; t < m.triangleCount; ++t)
            {
                const std::array<uint32_t, 3> tri = MeshletTriangle(ml, m, t);
                float p[3][3];
                for (uint32_t k = 0u; k < 3u; ++k)
                {
                    const float* local = &sphere.positions[tri[k] * 3u];
                    for (uint32_t row = 0u; row < 3u; ++row)
                        p[k][row] = MatAt(world, row, 0u) * local[0] + MatAt(world, row, 1u) * local[1] +
                                    MatAt(world, row, 2u) * local[2] + MatAt(world, row, 3u);
                }
                if (result == mc::MeshletCullResult::Cone)
                {
                    float e1[3], e2[3];
                    for (uint32_t k = 0u; k < 3u; ++k)
                    {
                        e1[k] = p[1][k] - p[0][k];
                        e2[k] = p[2][k] - p[0][k];
                    }
                    const float n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                                         e1[0] * e2[1] - e1[1] * e2[0] };
                    // A front face points against the ray: perspective camera at the
                    // origin dot(n, camera - p0) > 0, orthographic dot(n, -dir) > 0.
                    const float facing = orthographic
                        ? -(n[0] * view.viewDirection[0] + n[1] * view.viewDirection[1] + n[2] * view.viewDirection[2])
                        : -(n[0] * p[0][0] + n[1] * p[0][1] + n[2] * p[0][2]);
                    conservative = conservative && facing <= 1e-6f;
                }
                else if (result == mc::MeshletCullResult::Frustum)
                {
                    bool outsideOne = false;
                    for (const auto& plane : view.planes)
                        outsideOne = outsideOne || (PlaneDistance(plane, p[0]) < 0.0f &&
                                                    PlaneDistance(plane, p[1]) < 0.0f &&
                                                    PlaneDistance(plane, p[2]) < 0.0f);
                    conservative = conservative && outsideOne;
                }
            }
        }
        CHECK(ctx, conservative);
        CHECK(ctx, counts[static_cast<uint32_t>(mc::MeshletCullResult::Visible)] > 0u);
        if (variant == 1)
            CHECK_EQ(ctx, counts[static_cast<uint32_t>(mc::MeshletCullResult::Cone)], 0u);
        else
            CHECK(ctx, counts[static_cast<uint32_t>(mc::MeshletCullResult::Cone)] > 0u);
        if (variant == 2)
            CHECK(ctx, counts[static_cast<uint32_t>(mc::MeshletCullResult::Frustum)] > 0u);
    }
}

void TestMeshletCullHiZ(test::TestContext& ctx)
{
    float vp[16];
    MakeViewProj(vp);
    mc::MeshletCullView view = CullView(vp);
    float world[16];
    IdentityMatrix(world);
    const assets::Meshlet m{ 0u, 0u, 3u, 1u };
    assets::MeshletBounds b{};
    b.center[2] = 5.0f;
    b.radius = 0.3f;
    // Wall at z = 2 (reversed depth kNear / 2) in front of it: occluded.
    const DepthImage wall = Flat(64u, 64u, kNear / 2.0f);
    view.layout = &wall.layout;
    view.pyramid = &wall.pyramid;
    view.depthWidth = 64.0f;
    view.depthHeight = 64.0f;
    CHECK(ctx, mc::MeshletCullCpu(m, b, world, 1.0f, true, view) == mc::MeshletCullResult::Occluded);
    // Sky everywhere: visible.
    const DepthImage sky = Flat(64u, 64u, 0.0f);
    view.layout = &sky.layout;
    view.pyramid = &sky.pyramid;
    CHECK(ctx, mc::MeshletCullCpu(m, b, world, 1.0f, true, view) == mc::MeshletCullResult::Visible);
    // Its own front in the depth (the phase 1 depth holds the object): visible.
    const DepthImage own = Flat(64u, 64u, kNear / (5.0f - 0.3f));
    view.layout = &own.layout;
    view.pyramid = &own.pyramid;
    CHECK(ctx, mc::MeshletCullCpu(m, b, world, 1.0f, true, view) == mc::MeshletCullResult::Visible);
    // Without a pyramid (phase 1): no Hi-Z test.
    view.pyramid = nullptr;
    view.layout = &wall.layout;
    CHECK(ctx, mc::MeshletCullCpu(m, b, world, 1.0f, true, view) == mc::MeshletCullResult::Visible);
}

void TestMeshPathSelection(test::TestContext& ctx)
{
    struct Limits
    {
        uint32_t maxMeshOutputVertices = 64u, maxMeshOutputPrimitives = 124u, maxMeshOutputComponents = 32u;
        uint32_t meshOutputPerVertexGranularity = 32u, meshOutputPerPrimitiveGranularity = 32u;
        uint32_t maxMeshOutputMemorySize = 16384u, maxMeshPayloadAndOutputMemorySize = 16384u;
        uint32_t maxTaskWorkGroupSize[1] = {32u}, maxTaskWorkGroupInvocations = 32u;
        uint32_t maxMeshWorkGroupSize[1] = {32u}, maxMeshWorkGroupInvocations = 32u;
        uint32_t maxMeshWorkGroupCount[1] = {32u}, maxMeshWorkGroupTotalCount = 32u;
        uint32_t maxTaskPayloadSize = 136u, maxTaskSharedMemorySize = 4u;
        uint32_t maxTaskPayloadAndSharedMemorySize = 140u, maxMeshPayloadAndSharedMemorySize = 136u;
        uint32_t maxTaskWorkGroupCount[1] = {4u}, maxTaskWorkGroupTotalCount = 3u;
    } p;
    using engine::renderer::vulkan::MeshTaskGroupLimit;
    CHECK_EQ(ctx, MeshTaskGroupLimit(true, true, p), 3u);
    CHECK_EQ(ctx, MeshTaskGroupLimit(false, true, p), 0u);
    CHECK_EQ(ctx, MeshTaskGroupLimit(true, false, p), 0u);
    CHECK_EQ(ctx, MeshTaskGroupLimit(false, false, p), 0u);
    for (auto field : { &Limits::maxMeshOutputVertices, &Limits::maxMeshOutputPrimitives,
                         &Limits::maxTaskPayloadSize, &Limits::maxMeshWorkGroupInvocations,
                         &Limits::maxTaskPayloadAndSharedMemorySize })
    {
        auto reduced = p;
        --(reduced.*field);
        CHECK_EQ(ctx, MeshTaskGroupLimit(true, true, reduced), 0u);
    }
    p.meshOutputPerVertexGranularity = 256u;
    CHECK_EQ(ctx, MeshTaskGroupLimit(true, true, p), 0u);
    using Mode = mc::MeshletPath;
    CHECK(ctx, mc::PreferIndexedLod(Mode::Auto, 1u, 3072u));
    CHECK(ctx, !mc::PreferIndexedLod(Mode::Auto, 1u, 3075u));
    CHECK(ctx, !mc::PreferIndexedLod(Mode::Auto, 0u, 3072u));
    CHECK(ctx, !mc::PreferIndexedLod(Mode::Mesh, 2u, 96u));
    CHECK(ctx, !mc::PreferIndexedLod(Mode::Compute, 2u, 96u));
    CHECK_EQ(ctx, mc::MeshDrawGroups(Mode::Auto, 32u, 1u), 1u);
    CHECK_EQ(ctx, mc::MeshDrawGroups(Mode::Mesh, 33u, 1u), 0u);
    CHECK_EQ(ctx, mc::MeshDrawGroups(Mode::Mesh, 33u, 2u), 2u);
    CHECK_EQ(ctx, mc::MeshDrawGroups(Mode::Mesh, 1u, 0u), 0u);
    CHECK_EQ(ctx, mc::MeshDrawGroups(Mode::Compute, 10u, 1u), 0u);
    CHECK_EQ(ctx, mc::MeshDrawGroups(Mode::Direct, 10u, 1u), 0u);
    CHECK_EQ(ctx, mc::MeshDrawGroups(Mode::Auto, 0u, 1u), 0u);
    CHECK_EQ(ctx, mc::MeshDrawGroups(Mode::Mesh, ~0u, ~0u), 1u << 27u);

    VertexLayout layout{};
    layout.bindings.push_back({ 0u, 48u });
    layout.attributes = { { VertexSemantic::Position, Format::RGB32_FLOAT, 0u, 0u },
                          { VertexSemantic::Normal, Format::RGB32_FLOAT, 0u, 12u },
                          { VertexSemantic::Tangent, Format::RGBA32_FLOAT, 0u, 24u },
                          { VertexSemantic::TexCoord0, Format::RG32_FLOAT, 0u, 40u } };
    uint32_t uv = 0u;
    CHECK_EQ(ctx, mc::MeshVertexVariant("// KROM_MESH_VARIANT_PBR", layout, 48u, uv), 1u);
    CHECK_EQ(ctx, uv, 40u);
    CHECK_EQ(ctx, mc::MeshVertexVariant("custom", layout, 48u, uv), 0u);
    layout.attributes.back().offset = 44u;
    CHECK_EQ(ctx, mc::MeshVertexVariant("// KROM_MESH_VARIANT_LIT", layout, 48u, uv), 0u);
    const auto mixed = mc::PlanMeshletRanges({ 0u, 30u, 3u }, 30u);
    CHECK_EQ(ctx, mixed.placed, 1u);
    CHECK_EQ(ctx, mixed.overBudget, 1u);
    CHECK_EQ(ctx, mixed.firstIndex[0], mc::kMeshletNoRange);
    CHECK_EQ(ctx, mixed.firstIndex[1], 0u);
    CHECK_EQ(ctx, mixed.firstIndex[2], mc::kMeshletNoRange);
    CHECK_EQ(ctx, mc::PlanMeshletRanges({ 30u }, 29u).placed, 0u);
}

void TestMeshShaders(test::TestContext& ctx)
{
    PipelineDesc pd{};
    pd.shaderStages.push_back({ ShaderHandle{1u}, ShaderStageMask::Task });
    pd.shaderStages.push_back({ ShaderHandle{2u}, ShaderStageMask::Mesh });
    const auto key = PipelineKey::From(pd, {});
    pd.shaderStages[0].handle.value++;
    CHECK(ctx, !(key == PipelineKey::From(pd, {})));
    pd.shaderStages[0].handle.value--;
    pd.shaderStages[1].handle.value++;
    CHECK(ctx, key.Hash() != PipelineKey::From(pd, {}).Hash());

    if (FindShaderTool(ShaderTool::Dxc).path.empty())
        return;
    for (const char* define : { "KROM_DRAW_TASK", "KROM_DRAW_PBR", "KROM_DRAW_LIT", "KROM_DRAW_UNLIT" })
    {
        const auto stage = std::strcmp(define, "KROM_DRAW_TASK") == 0 ? assets::ShaderStage::Task : assets::ShaderStage::Mesh;
        const std::string source = std::string("#define ") + define + " 1\n#include \"meshlet_draw.hlsl\"\n";
        assets::CompiledShaderArtifact spv{};
        CHECK(ctx, Compile(source.c_str(), stage, assets::ShaderTargetProfile::Vulkan_SPIRV, spv, define));
        CHECK(ctx, !spv.bytecode.empty() && spv.stage == stage);
    }
}

void TestMeshletRanges(test::TestContext& ctx)
{
    // Budget 600: the second does not fit, the fourth still does; zero = no job.
    const mc::MeshletRangePlan plan = mc::PlanMeshletRanges({ 300u, 600u, 0u, 200u }, 600u);
    CHECK_EQ(ctx, plan.firstIndex.size(), size_t(4u));
    CHECK_EQ(ctx, plan.firstIndex[0], 0u);
    CHECK_EQ(ctx, plan.firstIndex[1], mc::kMeshletNoRange);
    CHECK_EQ(ctx, plan.firstIndex[2], mc::kMeshletNoRange);
    CHECK_EQ(ctx, plan.firstIndex[3], 300u);
    CHECK_EQ(ctx, plan.totalIndices, uint64_t(500u));
    CHECK_EQ(ctx, plan.placed, 2u);
    CHECK_EQ(ctx, plan.overBudget, 1u);
    // Exactly the budget fits; budget 0 fits nothing.
    const mc::MeshletRangePlan exact = mc::PlanMeshletRanges({ 300u, 300u }, 600u);
    CHECK_EQ(ctx, exact.placed, 2u);
    CHECK_EQ(ctx, exact.firstIndex[1], 300u);
    const mc::MeshletRangePlan zero = mc::PlanMeshletRanges({ 3u }, 0u);
    CHECK_EQ(ctx, zero.placed, 0u);
    CHECK_EQ(ctx, zero.overBudget, 1u);
    CHECK(ctx, mc::PlanMeshletRanges({}, 100u).firstIndex.empty());
    // Threads of one dispatch: a candidate over the limit uses none of it, a later
    // smaller one still fits (the limit is exact).
    {
        const std::vector<uint32_t> threads = { 40u, 70u, 60u };
        const mc::MeshletRangePlan t = mc::PlanMeshletRanges({ 30u, 30u, 30u }, 1000u, &threads, 100u);
        CHECK_EQ(ctx, t.firstIndex[0], 0u);
        CHECK_EQ(ctx, t.firstIndex[1], mc::kMeshletNoRange);
        CHECK_EQ(ctx, t.firstIndex[2], 30u);
        CHECK_EQ(ctx, t.totalThreads, uint64_t(100u));
        CHECK_EQ(ctx, t.overBudget, 1u);
        // A candidate dropped on the index budget alone (its 40 threads would fit)
        // takes no threads either.
        const std::vector<uint32_t> t2 = { 40u, 50u };
        const mc::MeshletRangePlan u = mc::PlanMeshletRanges({ 2000u, 30u }, 1000u, &t2, 50u);
        CHECK_EQ(ctx, u.firstIndex[0], mc::kMeshletNoRange);
        CHECK_EQ(ctx, u.firstIndex[1], 0u);
        // The real limit: 65535 groups of 64.
        const std::vector<uint32_t> t3 = { mc::kMeshletMaxThreads, 1u };
        const mc::MeshletRangePlan v = mc::PlanMeshletRanges({ 3u, 3u }, 1000u, &t3);
        CHECK_EQ(ctx, v.placed, 1u);
        CHECK_EQ(ctx, v.totalThreads, uint64_t(4194240u));
    }
    // Byte offsets of the shader stay within uint32 whatever the budget.
    const mc::MeshletRangePlan huge = mc::PlanMeshletRanges({ 0x30000000u, 0x30000000u }, ~0ull);
    CHECK_EQ(ctx, huge.placed, 1u);
    CHECK(ctx, huge.totalIndices * 4u <= 0xFFFFFFFFull);
}

void TestMeshletShadersCompile(test::TestContext& ctx)
{
    // Vulkan: the shared pipeline layout must expose the constant buffer of the
    // kernels (b3 per view) to compute, or they read zeros there.
    const PipelineBindingLayoutDesc layout = BuildEnginePipelineBindingLayout();
    bool perView = false;
    for (uint32_t i = 0u; i < layout.rangeCount; ++i)
    {
        const BindingRangeDesc& range = layout.ranges[i];
        if (range.type == DescriptorType::ConstantBuffer && HasFlag(range.visibility, ShaderStageMask::Compute))
            perView = perView || range.registerBase == BindingRegisterRanges::CB(CBSlots::PerPass);
    }
    CHECK(ctx, perView);

    const bool dxc = !FindShaderTool(ShaderTool::Dxc).path.empty();
    for (const char* define : { "KROM_MESHLET_INIT", "KROM_MESHLET_PHASE1", "KROM_MESHLET_PHASE2",
                                "KROM_MESHLET_FINISH1", "KROM_MESHLET_FINISH2", "KROM_MESHLET_DRAW_STATS" })
    {
        const std::string source = std::string("#define ") + define + " 1\n#include \"meshlet_cull.hlsl\"\n";
        assets::CompiledShaderArtifact cs{};
        if (dxc)
            CHECK(ctx, Compile(source.c_str(), assets::ShaderStage::Compute, assets::ShaderTargetProfile::Vulkan_SPIRV,
                               cs, define));
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
        assets::CompiledShaderArtifact dx{};
        CHECK(ctx, Compile(source.c_str(), assets::ShaderStage::Compute, assets::ShaderTargetProfile::DirectX11_SM5,
                           dx, define));
#endif
    }
    if (!dxc)
        std::fprintf(stdout, "  # test_gpu_draw.cpp: dxc.exe not found, Vulkan compile of the meshlet shaders skipped\n");
}

#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
// Buffers and views of the WARP run.
struct WarpMeshletBuffers
{
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    bool ok = true;

    Microsoft::WRL::ComPtr<ID3D11Buffer> Make(const void* data, UINT bytes, UINT bind, UINT misc, UINT stride)
    {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = bytes;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = bind;
        d.MiscFlags = misc;
        d.StructureByteStride = stride;
        D3D11_SUBRESOURCE_DATA init{ data, 0u, 0u };
        Microsoft::WRL::ComPtr<ID3D11Buffer> b;
        ok = ok && SUCCEEDED(device->CreateBuffer(&d, data ? &init : nullptr, &b));
        return b;
    }
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> Srv(ID3D11Buffer* b, UINT elements, bool raw)
    {
        D3D11_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = raw ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_UNKNOWN;
        d.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        d.BufferEx.NumElements = elements;
        d.BufferEx.Flags = raw ? D3D11_BUFFEREX_SRV_FLAG_RAW : 0u;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> v;
        ok = ok && b && SUCCEEDED(device->CreateShaderResourceView(b, &d, &v));
        return v;
    }
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> Uav(ID3D11Buffer* b, UINT elements, bool raw)
    {
        D3D11_UNORDERED_ACCESS_VIEW_DESC d{};
        d.Format = raw ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_UNKNOWN;
        d.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        d.Buffer.NumElements = elements;
        d.Buffer.Flags = raw ? D3D11_BUFFER_UAV_FLAG_RAW : 0u;
        Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> v;
        ok = ok && b && SUCCEEDED(device->CreateUnorderedAccessView(b, &d, &v));
        return v;
    }
    std::vector<uint32_t> Read(ID3D11Buffer* b, UINT bytes)
    {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = bytes;
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Microsoft::WRL::ComPtr<ID3D11Buffer> staging;
        std::vector<uint32_t> out(bytes / 4u, 0u);
        if (FAILED(device->CreateBuffer(&d, nullptr, &staging)))
            return out;
        context->CopyResource(staging.Get(), b);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)))
        {
            std::memcpy(out.data(), mapped.pData, bytes);
            context->Unmap(staging.Get(), 0u);
        }
        return out;
    }
};
#endif

// The kernels of shaders/meshlet_cull.hlsl on WARP against MeshletCullCpu. Three
// items: item 1 the sphere, item 0 the sphere with its instance not drawn (stays
// empty, writes nothing), item 2 the sphere with a range of one triangle (draws
// nothing, nothing written past the range). Phase 1 (frustum + cone), phase 2
// against sky (the same set) and against a wall (nothing), the late prepass
// record, the counters.
void TestMeshletKernelsOnWarp(test::TestContext& ctx)
{
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    using Microsoft::WRL::ComPtr;
    const auto target = assets::ShaderTargetProfile::DirectX11_SM5;
    std::array<assets::CompiledShaderArtifact, 6> compiled{};
    const char* const kDefines[6] = { "KROM_MESHLET_INIT", "KROM_MESHLET_PHASE1", "KROM_MESHLET_PHASE2",
                                      "KROM_MESHLET_FINISH1", "KROM_MESHLET_FINISH2", "KROM_MESHLET_DRAW_STATS" };
    bool compiledOk = true;
    for (size_t i = 0u; i < compiled.size(); ++i)
    {
        const std::string source = std::string("#define ") + kDefines[i] + " 1\n#include \"meshlet_cull.hlsl\"\n";
        compiledOk = compiledOk && Compile(source.c_str(), assets::ShaderStage::Compute, target, compiled[i], kDefines[i]);
    }
    CHECK(ctx, compiledOk);
    if (!compiledOk)
        return;
    WarpMeshletBuffers w;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                 &w.device, nullptr, &w.context)))
    {
        CHECK(ctx, false);
        return;
    }
    std::array<ComPtr<ID3D11ComputeShader>, 6> shaders;
    for (size_t i = 0u; i < compiled.size(); ++i)
        w.ok = w.ok && SUCCEEDED(w.device->CreateComputeShader(compiled[i].bytecode.data(), compiled[i].bytecode.size(),
                                                               nullptr, &shaders[i]));

    const float center[3] = { 0.0f, 0.0f, 0.0f };
    const assets::SubMeshData sphere = MakeMeshletSphere(48u, 96u, 1.0f, center);
    const assets::SubMeshMeshlets& ml = sphere.meshlets;
    uint32_t triangles = 0u;
    for (const assets::Meshlet& m : ml.meshlets)
        triangles += m.triangleCount;

    const UINT srvBind = D3D11_BIND_SHADER_RESOURCE;
    const UINT uavBind = D3D11_BIND_UNORDERED_ACCESS;
    const UINT rawMisc = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    const UINT structMisc = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    const UINT meshletCount = static_cast<UINT>(ml.meshlets.size());
    const UINT vertexRefs = static_cast<UINT>(ml.meshletVertices.size());
    const UINT triangleBytes = static_cast<UINT>(ml.meshletTriangles.size());
    // As in the meshlet pool: the submesh's data after other data (garbage here, so
    // a wrong offset shows), all jobs in one dispatch.
    constexpr uint32_t kMeshletPad = 5u, kVertexPad = 7u, kTriangleWordPad = 3u;
    std::vector<assets::Meshlet> poolMeshlets(kMeshletPad, assets::Meshlet{ 0u, 0u, 64u, 124u });
    poolMeshlets.insert(poolMeshlets.end(), ml.meshlets.begin(), ml.meshlets.end());
    std::vector<assets::MeshletBounds> poolBounds(kMeshletPad);
    for (assets::MeshletBounds& b : poolBounds)
        b.radius = 1e6f;
    poolBounds.insert(poolBounds.end(), ml.bounds.begin(), ml.bounds.end());
    std::vector<uint32_t> poolVertices(kVertexPad, 0xBADu);
    poolVertices.insert(poolVertices.end(), ml.meshletVertices.begin(), ml.meshletVertices.end());
    std::vector<uint8_t> poolTriangles(kTriangleWordPad * 4u, 0xEEu);
    poolTriangles.insert(poolTriangles.end(), ml.meshletTriangles.begin(), ml.meshletTriangles.end());
    const UINT poolMeshletCount = static_cast<UINT>(poolMeshlets.size());
    auto meshlets = w.Make(poolMeshlets.data(), poolMeshletCount * 16u, srvBind, structMisc, 16u);
    auto bounds = w.Make(poolBounds.data(), poolMeshletCount * 48u, srvBind, structMisc, 48u);
    auto vertices = w.Make(poolVertices.data(), static_cast<UINT>(poolVertices.size() * 4u), srvBind, rawMisc, 0u);
    auto tris = w.Make(poolTriangles.data(), static_cast<UINT>(poolTriangles.size()), srvBind, rawMisc, 0u);
    auto meshletsSrv = w.Srv(meshlets.Get(), poolMeshletCount, false);
    auto boundsSrv = w.Srv(bounds.Get(), poolMeshletCount, false);
    auto verticesSrv = w.Srv(vertices.Get(), static_cast<UINT>(poolVertices.size()), true);
    auto trisSrv = w.Srv(tris.Get(), static_cast<UINT>(poolTriangles.size() / 4u), true);
    (void)vertexRefs;
    (void)triangleBytes;

    const uint32_t itemCount = 3u;
    const uint32_t capacity = triangles * 3u;
    const uint32_t totalIndices = 2u * capacity + 3u + 64u;   // + sentinels past the last range

    // Argument records as the instance culling leaves them: instance counts set
    // (item 0 not drawn), index counts and first index of the item.
    std::vector<uint32_t> argsInit(3u * itemCount * 5u, 0u);
    for (uint32_t region = 0u; region < 3u; ++region)
        for (uint32_t item = 0u; item < itemCount; ++item)
        {
            uint32_t* rec = &argsInit[(region * itemCount + item) * 5u];
            rec[0] = 999u;
            rec[1] = item == 0u ? 0u : 1u;
            rec[2] = 77u;
        }
    const UINT argsBytes = static_cast<UINT>(argsInit.size() * 4u);
    auto args = w.Make(argsInit.data(), argsBytes, uavBind, rawMisc, 0u);
    auto argsUav = w.Uav(args.Get(), static_cast<UINT>(argsInit.size()), true);
    const std::vector<uint32_t> indicesInit(totalIndices, 0xDEADBEEFu);
    auto indices = w.Make(indicesInit.data(), totalIndices * 4u, uavBind, rawMisc, 0u);
    auto indicesUav = w.Uav(indices.Get(), totalIndices, true);
    const std::vector<uint32_t> countersInit(8u, 12345u);
    auto counters = w.Make(countersInit.data(), 32u, uavBind, structMisc, 4u);
    auto countersUav = w.Uav(counters.Get(), 8u, false);

    // Camera at the origin looking along +z, the sphere 4 in front: a part faces away.
    float vp[16];
    MakeViewProj(vp);
    float world[16];
    IdentityMatrix(world);
    MatAt(world, 2u, 3u) = 4.0f;
    const DepthImage sky = Flat(64u, 64u, 0.0f);
    const DepthImage wall = Flat(64u, 64u, kNear / 2.0f);
    auto skyPyramid = w.Make(sky.pyramid.data(), static_cast<UINT>(sky.pyramid.size() * 8u), srvBind, structMisc, 8u);
    auto wallPyramid = w.Make(wall.pyramid.data(), static_cast<UINT>(wall.pyramid.size() * 8u), srvBind, structMisc, 8u);
    auto skySrv = w.Srv(skyPyramid.Get(), static_cast<UINT>(sky.pyramid.size()), false);
    auto wallSrv = w.Srv(wallPyramid.Get(), static_cast<UINT>(wall.pyramid.size()), false);

    mc::MeshletCullViewConstants viewConstants{};
    std::memcpy(viewConstants.viewProj, vp, sizeof(vp));
    mc::MeshletFrustumPlanes(vp, viewConstants.planes);
    viewConstants.counts[0] = 3u;
    viewConstants.counts[1] = itemCount;
    viewConstants.counts[2] = mc::kMeshletViewStats;
    viewConstants.depthSize[0] = 64.0f;
    viewConstants.depthSize[1] = 64.0f;
    viewConstants.layout = hiz::MakeHiZLayoutConstants(sky.layout);
    auto viewCb = w.Make(&viewConstants, static_cast<UINT>((sizeof(viewConstants) + 15u) & ~size_t(15u)),
                         D3D11_BIND_CONSTANT_BUFFER, 0u, 0u);
    // Jobs: item 1 the sphere, item 0 not drawn, item 2 a range too small (overflow).
    std::array<mc::MeshletCullJob, 3> jobs{};
    const uint32_t jobItems[3] = { 1u, 0u, 2u };
    const uint32_t jobFirst[3] = { 0u, capacity, 2u * capacity };
    const uint32_t jobCapacity[3] = { capacity, capacity, 3u };
    for (uint32_t j = 0u; j < 3u; ++j)
    {
        mc::MeshletCullJob& job = jobs[j];
        job.itemIndex = jobItems[j];
        job.firstIndex = jobFirst[j];
        job.capacity = jobCapacity[j];
        job.meshletCount = meshletCount;
        job.firstThread = j * meshletCount;
        job.meshletFirst = kMeshletPad;
        job.vertexFirst = kVertexPad;
        job.triangleByteOffset = kTriangleWordPad * 4u;
        CHECK(ctx, mc::MeshletJobSetObject(job, world, true, CullView(vp)));
    }
    viewConstants.counts[3] = 3u * meshletCount;
    viewCb = w.Make(&viewConstants, static_cast<UINT>((sizeof(viewConstants) + 15u) & ~size_t(15u)),
                    D3D11_BIND_CONSTANT_BUFFER, 0u, 0u);
    auto jobsBuffer = w.Make(jobs.data(), static_cast<UINT>(sizeof(jobs)), srvBind, structMisc,
                             static_cast<UINT>(sizeof(mc::MeshletCullJob)));
    auto jobsSrv = w.Srv(jobsBuffer.Get(), 3u, false);
    CHECK(ctx, w.ok);
    if (!w.ok)
        return;

    const auto run = [&](size_t kernel, ID3D11ShaderResourceView* pyramid) {
        ID3D11Buffer* view = viewCb.Get();
        w.context->CSSetConstantBuffers(3u, 1u, &view);
        ID3D11ShaderResourceView* srvs[6] = { meshletsSrv.Get(), boundsSrv.Get(), verticesSrv.Get(), trisSrv.Get(),
                                              pyramid, jobsSrv.Get() };
        w.context->CSSetShaderResources(10u, 6u, srvs);
        ID3D11UnorderedAccessView* uavs[3] = { argsUav.Get(), indicesUav.Get(), countersUav.Get() };
        w.context->CSSetUnorderedAccessViews(0u, 3u, uavs, nullptr);
        w.context->CSSetShader(shaders[kernel].Get(), nullptr, 0u);
        if (kernel == 5u)
            w.context->Dispatch(3u, 1u, 1u);  // include a padded group
        else if (kernel == 1u || kernel == 2u)
            w.context->Dispatch((3u * meshletCount + 63u) / 64u, 1u, 1u);   // all jobs at once
        else
            w.context->Dispatch(1u, 1u, 1u);
    };
    const auto record = [&](const std::vector<uint32_t>& a, uint32_t region, uint32_t item) {
        return &a[(region * itemCount + item) * 5u];
    };
    using Triangle = std::array<uint32_t, 3>;
    const auto trianglesOf = [](const std::vector<uint32_t>& idx, uint32_t first, uint32_t count) {
        std::vector<Triangle> out;
        for (uint32_t i = 0u; i + 2u < count; i += 3u)
            out.push_back({ idx[first + i], idx[first + i + 1u], idx[first + i + 2u] });
        std::sort(out.begin(), out.end());
        return out;
    };

    // Expected set (CPU reference, phase 1).
    const mc::MeshletCullView cpuView = CullView(vp);
    std::vector<Triangle> expected;
    uint32_t culledMeshlets = 0u;
    for (size_t i = 0u; i < ml.meshlets.size(); ++i)
    {
        if (mc::MeshletCullCpu(ml.meshlets[i], ml.bounds[i], world, 1.0f, true, cpuView) !=
            mc::MeshletCullResult::Visible)
        {
            ++culledMeshlets;
            continue;
        }
        for (uint32_t t = 0u; t < ml.meshlets[i].triangleCount; ++t)
            expected.push_back(MeshletTriangle(ml, ml.meshlets[i], t));
    }
    std::sort(expected.begin(), expected.end());
    CHECK(ctx, culledMeshlets > 0u && !expected.empty());
    const uint32_t expectedIndices = static_cast<uint32_t>(expected.size() * 3u);

    // Init + phase 1 + clamp.
    run(0u, skySrv.Get());
    run(1u, skySrv.Get());
    run(3u, skySrv.Get());
    std::vector<uint32_t> a = w.Read(args.Get(), argsBytes);
    std::vector<uint32_t> idx = w.Read(indices.Get(), totalIndices * 4u);
    CHECK_EQ(ctx, record(a, 0u, 1u)[0], expectedIndices);
    CHECK_EQ(ctx, record(a, 0u, 1u)[1], 1u);              // instance count untouched
    CHECK_EQ(ctx, record(a, 0u, 1u)[2], 0u);              // first index of the range
    CHECK(ctx, trianglesOf(idx, 0u, record(a, 0u, 1u)[0]) == expected);
    CHECK_EQ(ctx, record(a, 0u, 0u)[0], 0u);              // not drawn: empty
    CHECK_EQ(ctx, record(a, 0u, 0u)[2], capacity);
    CHECK_EQ(ctx, idx[capacity], 0xDEADBEEFu);            // nothing written for it
    CHECK_EQ(ctx, record(a, 0u, 2u)[0], 0u);              // overflowed its range: draws nothing
    bool untouched = true;
    for (uint32_t i = 2u * capacity + 3u; i < totalIndices; ++i)
        untouched = untouched && idx[i] == 0xDEADBEEFu;   // nothing past the last range
    CHECK(ctx, untouched);
    CHECK_EQ(ctx, record(a, 1u, 1u)[0], 0u);              // phase 2 records cleared by init
    CHECK_EQ(ctx, record(a, 2u, 1u)[2], 0u);

    // Phase 2 against sky: the same set; the late prepass gets the opaque record.
    run(2u, skySrv.Get());
    run(4u, skySrv.Get());
    a = w.Read(args.Get(), argsBytes);
    idx = w.Read(indices.Get(), totalIndices * 4u);
    CHECK_EQ(ctx, record(a, 2u, 1u)[0], expectedIndices);
    CHECK_EQ(ctx, record(a, 1u, 1u)[0], record(a, 2u, 1u)[0]);
    CHECK(ctx, trianglesOf(idx, 0u, record(a, 2u, 1u)[0]) == expected);
    CHECK_EQ(ctx, record(a, 2u, 0u)[0], 0u);
    CHECK_EQ(ctx, record(a, 2u, 2u)[0], 0u);
    CHECK_EQ(ctx, record(a, 1u, 2u)[0], 0u);
    const std::vector<uint32_t> c = w.Read(counters.Get(), 32u);
    // Two of the three jobs are tested (the sphere and the small one); the small
    // one writes at most a meshlet of one triangle.
    CHECK_EQ(ctx, c[4], 2u * meshletCount);
    CHECK_EQ(ctx, c[5], 2u * culledMeshlets);
    CHECK_EQ(ctx, c[6], 2u * triangles);
    CHECK(ctx, c[7] >= static_cast<uint32_t>(expected.size()) && c[7] <= static_cast<uint32_t>(expected.size()) + 1u);
    CHECK_EQ(ctx, c[0], 12345u);                          // counters of the instance culling untouched

    // Init again, phase 2 against a wall in front: nothing survives.
    run(0u, wallSrv.Get());
    run(2u, wallSrv.Get());
    run(4u, wallSrv.Get());
    a = w.Read(args.Get(), argsBytes);
    CHECK_EQ(ctx, record(a, 2u, 1u)[0], 0u);
    CHECK_EQ(ctx, record(a, 1u, 1u)[0], 0u);
    CHECK_EQ(ctx, record(a, 2u, 1u)[1], 1u);

    // Task counters: skip the compute prefix, skip the invisible item, and
    // use the selected coarse LOD on the remaining job. Leave args intact.
    viewConstants.counts[0] = 1u;
    viewConstants.depthSize[2] = 2.f;
    viewCb = w.Make(&viewConstants, static_cast<UINT>((sizeof(viewConstants) + 15u) & ~size_t(15u)),
                    D3D11_BIND_CONSTANT_BUFFER, 0u, 0u);
    auto taskJobs = jobs;
    taskJobs[2].meshletCount = 1u;
    taskJobs[2].pad[0] = kMeshletPad;
    taskJobs[2].scale[1] = static_cast<float>(meshletCount);
    taskJobs[2].scale[2] = 1.f;
    taskJobs[2].scale[3] = 1.f;
    auto taskBuffer = w.Make(taskJobs.data(), static_cast<UINT>(sizeof(taskJobs)), srvBind, structMisc,
                             static_cast<UINT>(sizeof(mc::MeshletCullJob)));
    auto indexedSrv = jobsSrv;
    jobsSrv = w.Srv(taskBuffer.Get(), 3u, false);
    run(0u, skySrv.Get());
    const auto originalArgs = w.Read(args.Get(), argsBytes);
    run(5u, skySrv.Get());
    auto stats = w.Read(counters.Get(), 32u);
    CHECK_EQ(ctx, stats[4], meshletCount);
    CHECK_EQ(ctx, stats[5], culledMeshlets);
    CHECK_EQ(ctx, stats[6], triangles);
    CHECK_EQ(ctx, stats[7], static_cast<uint32_t>(expected.size()));
    CHECK(ctx, w.Read(args.Get(), argsBytes) == originalArgs);
    run(5u, wallSrv.Get());
    stats = w.Read(counters.Get(), 32u);
    CHECK_EQ(ctx, stats[4], 2u * meshletCount);
    CHECK_EQ(ctx, stats[5], culledMeshlets + meshletCount);
    CHECK_EQ(ctx, stats[7], static_cast<uint32_t>(expected.size()));
    jobsSrv = indexedSrv;
    viewConstants.counts[0] = 3u;

    // Frozen culling: no Hi-Z test, the wall no longer hides anything; planes and
    // cone still cull (the same set as against the sky).
    viewConstants.counts[2] = mc::kMeshletViewStats | mc::kMeshletViewNoHiZ;
    viewCb = w.Make(&viewConstants, static_cast<UINT>((sizeof(viewConstants) + 15u) & ~size_t(15u)),
                    D3D11_BIND_CONSTANT_BUFFER, 0u, 0u);
    run(0u, wallSrv.Get());
    run(2u, wallSrv.Get());
    run(4u, wallSrv.Get());
    a = w.Read(args.Get(), argsBytes);
    idx = w.Read(indices.Get(), totalIndices * 4u);
    CHECK_EQ(ctx, record(a, 2u, 1u)[0], expectedIndices);
    CHECK(ctx, trianglesOf(idx, 0u, record(a, 2u, 1u)[0]) == expected);
    ID3D11UnorderedAccessView* noUav[3] = {};
    w.context->CSSetUnorderedAccessViews(0u, 3u, noUav, nullptr);
#else
    (void)ctx;
    std::fprintf(stdout, "  # test_gpu_draw.cpp: no DX11 backend, meshlet WARP run skipped\n");
#endif
}


std::atomic<int> g_meshletWarnings{ 0 };

// A backend without indirect draws (null): meshlet culling stays off and says so once.
void TestMeshletOffWithoutIndirect(test::TestContext& ctx)
{
    null_backend::NullDevice device;
    CHECK(ctx, device.Initialize(IDevice::DeviceDesc{}));
    CHECK(ctx, !device.SupportsDrawIndirect());
    auto settings = std::make_shared<mc::GpuDrawSettings>();
    settings->occlusionCulling.store(true);
    settings->meshletCulling.store(true);
    mc::GpuOcclusion occlusion(settings, std::make_shared<hiz::HiZResources>());
    g_meshletWarnings.store(0);
    Debug::SetLogObserver([](LogLevel level, const char* message) {
        if (level == LogLevel::Warning && message && std::strstr(message, "meshlet culling"))
            g_meshletWarnings.fetch_add(1);
    });
    const LogLevel oldLevel = Debug::MinLevel;
    Debug::MinLevel = LogLevel::Warning;
    CHECK(ctx, !occlusion.MeshletsPossible(device));
    CHECK(ctx, !occlusion.MeshletsPossible(device));
    CHECK(ctx, !occlusion.Active(device));
    Debug::MinLevel = oldLevel;
    Debug::SetLogObserver(nullptr);
    CHECK_EQ(ctx, g_meshletWarnings.load(), 1);
    occlusion.Release(&device);
    device.Shutdown();
}

} // namespace

int RunGpuDrawTests()
{
    engine::Debug::MinLevel = engine::LogLevel::Fatal;
    test::TestSuite suite("GpuDraw");
    suite.Add("Indirect args compute shader compiles for Vulkan", TestWriteArgsCompilesVulkan)
         .Add("Indirect draw from compute-written args equals the direct draw (WARP)", TestIndirectDrawOnWarp)
         .Add("Occlusion: box behind a full wall is hidden", TestCullFullyOccluded)
         .Add("Occlusion: partly visible box stays visible", TestCullPartlyVisible)
         .Add("Occlusion: odd pyramid sizes and screen edges", TestCullPyramidEdge)
         .Add("Occlusion: boxes at or in front of the near plane are visible", TestCullNearPlane)
         .Add("Occlusion: hidden is conservative against brute force", TestCullConservativeRandom)
         .Add("Occlusion: stable slots when the list changes", TestCullSlotMapping)
         .Add("Occlusion: buffer sizes are whole elements", TestCullBufferBytes)
         .Add("Occlusion: freeze and reset", TestCullFreezeDecision)
         .Add("Occlusion: culling shaders compile (Vulkan, DX11)", TestCullShadersCompile)
         .Add("Meshlets: frustum planes of the view", TestMeshletFrustumPlanes)
         .Add("Meshlets: cone rules (cutoff 1, mirrored, scaled, culling modes)", TestMeshletConeRules)
         .Add("Meshlets: projection classification, orthographic cone", TestMeshletProjection)
         .Add("Meshlets: culled meshlets hold no visible front face", TestMeshletCullConservative)
         .Add("Meshlets: Hi-Z test", TestMeshletCullHiZ)
         .Add("Mesh shaders: device limits, fallback and mixed jobs", TestMeshPathSelection)
         .Add("Mesh shaders: pipeline identity and SPIR-V variants", TestMeshShaders)
         .Add("Meshlets: index ranges within the budget, the rest falls back", TestMeshletRanges)
         .Add("Meshlets: culling shaders compile (Vulkan, DX11)", TestMeshletShadersCompile)
         .Add("Meshlets: kernels on WARP equal the CPU reference", TestMeshletKernelsOnWarp)
         .Add("Meshlets: off with one warning without indirect draws", TestMeshletOffWithoutIndirect);
    return suite.Run();
}
