// GPU-driven drawing: indirect draws with arguments written by a compute shader
// (WARP, DX11) against the direct draw; the Vulkan form of the shader compiles.
#include "TestFramework.hpp"
#include "addons/forward/GpuOcclusion.hpp"
#include "addons/hiz/HiZ.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/Debug.hpp"
#include "renderer/RendererTypes.hpp"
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
         .Add("Occlusion: culling shaders compile (Vulkan, DX11)", TestCullShadersCompile);
    return suite.Run();
}
