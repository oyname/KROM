// =============================================================================
// KROM Engine - tests/test_gi.cpp
// Tests for the surface cache GI series (doc/PLAN_GI.md).
//
// Package 2 (end of file): trace shaders compile for DX11 and Vulkan; the HLSL
// trace kernel on WARP against SceneBvh (CPU reference).
//
// Package 1 (below): MeshBvh, SceneBvh and MeshSceneBvh against brute force,
// refit/rebuild, change list, resting bit, timings.
//
// Package 0: the radiance cache inserts keys into a hash table with
// InterlockedCompareExchange on a RWStructuredBuffer<uint>. This test compiles
// such a compute shader for DX11 (FXC, cs_5_0) and Vulkan (DXC -spirv), runs
// the DX11 bytecode on WARP and checks the result, and checks that the SPIR-V
// contains OpAtomicCompareExchange.
// =============================================================================
#include "addons/scene_bvh/Bindings.hpp"
#include "addons/shadow/Bindings.hpp"
#include "TestFramework.hpp"
#include "ShaderTestTargets.hpp"
#include "addons/animation/AnimationComponents.hpp"
#include "addons/contact_shadow/ContactShadowPass.hpp"
#include "addons/null/NullDevice.hpp"
#include "addons/scene_bvh/SceneBvhFeature.hpp"
#include "addons/scene_bvh/PrepareWideBvh.hpp"
#include "addons/scene_bvh/OpacityBakeResult.hpp"
#include "addons/shadow/ShadowDenoise.hpp"
#include "renderer/MaterialGraphBinding.hpp"
#include "renderer/MaterialSystem.hpp"
#include "renderer/runtime/MaterialRuntimeBridge.hpp"
#include "renderer/FeatureRegistry.hpp"
#include "renderer/ShaderRuntime.hpp"
#include "addons/surface_cache/SurfaceCacheFeature.hpp"
#include "addons/surface_cache/SurfaceCacheGather.hpp"
#ifdef KROM_TESTS_HAVE_DDGI
#include "addons/ddgi/DdgiFeature.hpp"
#endif
#include "renderer/RenderExtractionContext.hpp"
#include "renderer/RenderFrameTypes.hpp"
#include "renderer/RenderSceneSnapshot.hpp"
#include "GltfImporter.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "addons/mesh_renderer/MeshSceneBvh.hpp"
#include "addons/radiance_cascades/RadianceCascadesFeature.hpp"
#include "assets/AssetPipeline.hpp"
#include "assets/AssetRegistry.hpp"
#include "collision/MeshBvh.hpp"
#include "collision/SceneBvh.hpp"
#include "collision/SkinnedBvh.hpp"
#include "collision/WideBvh.hpp"
#include "core/Debug.hpp"
#include "core/PathUtf8.hpp"
#include "ecs/Components.hpp"
#include "jobs/JobSystem.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "renderer/ShaderToolPaths.hpp"
#include "scene/Scene.hpp"
#include "SurfaceCachePass.hpp"
#include "renderer/RenderFrameConstants.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <random>
#include <string>
#include <vector>
#include <limits>

#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <wrl/client.h>
#endif

using namespace engine;
using namespace engine::renderer;

// test_gi_adaptive_hemisphere.cpp
void TestAdaptiveHemisphereRest(test::TestContext& ctx);
void TestAdaptiveHemisphereFewerRays(test::TestContext& ctx);
void TestAdaptiveHemisphereWeights(test::TestContext& ctx);
void TestAdaptiveHemisphereNewLight(test::TestContext& ctx);

namespace {

constexpr uint32_t kGiHashTableSize = 64u;
constexpr uint32_t kGiHashThreads   = 256u;   // 4 groups of 64
constexpr uint32_t kGiHashKeyCount  = 37u;    // distinct keys 1..37

// Open addressing with linear probing, as the cache will do it: claim an empty
// slot with CompareExchange, or find the slot that already holds the key, then
// count the thread there with InterlockedAdd.
const char* const kGiHashInsertCsHlsl = R"(
RWStructuredBuffer<uint> gKeys   : register(u0);
RWStructuredBuffer<uint> gCounts : register(u1);

static const uint kTableSize = 64u;
static const uint kEmpty     = 0u;

[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
    const uint key = (dtid.x % 37u) + 1u;
    uint slot = (key * 2654435761u) & (kTableSize - 1u);
    [loop] for (uint probe = 0u; probe < kTableSize; ++probe)
    {
        uint previous = kEmpty;
        InterlockedCompareExchange(gKeys[slot], kEmpty, key, previous);
        if (previous == kEmpty || previous == key)
        {
            InterlockedAdd(gCounts[slot], 1u);
            return;
        }
        slot = (slot + 1u) & (kTableSize - 1u);
    }
}
)";

// CPU expectation: thread x inserts key (x % 37) + 1.
uint32_t ExpectedCountForKey(uint32_t key)
{
    uint32_t count = 0u;
    for (uint32_t x = 0u; x < kGiHashThreads; ++x)
        if ((x % kGiHashKeyCount) + 1u == key)
            ++count;
    return count;
}

// Checks a filled table: every key 1..37 exactly once, with the right count,
// and nothing else.
void CheckHashTable(test::TestContext& ctx, const uint32_t* keys, const uint32_t* counts)
{
    std::vector<uint32_t> seen(kGiHashKeyCount + 1u, 0u);
    uint32_t total = 0u;
    for (uint32_t i = 0u; i < kGiHashTableSize; ++i)
    {
        if (keys[i] == 0u)
        {
            CHECK_EQ(ctx, counts[i], 0u);
            continue;
        }
        CHECK(ctx, keys[i] >= 1u && keys[i] <= kGiHashKeyCount);
        if (keys[i] < 1u || keys[i] > kGiHashKeyCount)
            continue;
        ++seen[keys[i]];
        CHECK_EQ(ctx, counts[i], ExpectedCountForKey(keys[i]));
        total += counts[i];
    }
    for (uint32_t key = 1u; key <= kGiHashKeyCount; ++key)
        CHECK_EQ(ctx, seen[key], 1u);
    CHECK_EQ(ctx, total, kGiHashThreads);
}

assets::ShaderAsset MakeHashInsertShader()
{
    assets::ShaderAsset cs{};
    cs.debugName = "GiHashInsertCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = kGiHashInsertCsHlsl;
    return cs;
}

// True if the SPIR-V module contains an instruction with this opcode.
bool SpirvHasOpcode(const std::vector<uint8_t>& bytecode, uint16_t opcode)
{
    if (bytecode.size() < 20u || bytecode.size() % 4u != 0u)
        return false;
    std::vector<uint32_t> words(bytecode.size() / 4u);
    std::memcpy(words.data(), bytecode.data(), bytecode.size());
    if (words[0] != 0x07230203u)   // SPIR-V magic
        return false;
    size_t i = 5u;                 // after the header
    while (i < words.size())
    {
        const uint32_t wordCount = words[i] >> 16u;
        if ((words[i] & 0xFFFFu) == opcode)
            return true;
        if (wordCount == 0u)
            return false;
        i += wordCount;
    }
    return false;
}

// Shared WARP harness for small compute tests with two uint output buffers.
template<class Verify>
void RunGiUintPair(test::TestContext& ctx, const assets::ShaderAsset& cs, uint32_t words, uint32_t groups, Verify verify)
{
    // WARP executes DXBC on Windows. Other hosts can still compile
    // these same compute test kernels to SPIR-V.
#if defined(_WIN32)
    constexpr auto target = assets::ShaderTargetProfile::DirectX11_SM5;
#else
    constexpr auto target = assets::ShaderTargetProfile::Vulkan_SPIRV;
#endif
    assets::CompiledShaderArtifact compiled{};
    std::string error;
    const bool ok = ShaderCompiler::CompileForTarget(cs, target, compiled, &error);
    if (!ok)
        std::fprintf(stderr, "test_gi.cpp: %s compile of %s failed: %s\n", ShaderCompiler::ToString(target), cs.debugName.c_str(), error.c_str());
    CHECK(ctx, ok);
    CHECK(ctx, !compiled.bytecode.empty());
    if (!ok || compiled.bytecode.empty())
        return;

#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> command;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                   D3D11_SDK_VERSION, &device, nullptr, &command);
    CHECK(ctx, SUCCEEDED(hr));
    if (FAILED(hr))
        return;

    ComPtr<ID3D11ComputeShader> shader;
    hr = device->CreateComputeShader(compiled.bytecode.data(), compiled.bytecode.size(), nullptr, &shader);
    CHECK(ctx, SUCCEEDED(hr));
    if (FAILED(hr))
        return;

    const auto makeBuffer = [&](ComPtr<ID3D11Buffer>& buffer, ComPtr<ID3D11UnorderedAccessView>& uav,
                                ComPtr<ID3D11Buffer>& staging) -> bool
    {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = words * sizeof(uint32_t);
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = sizeof(uint32_t);
        const std::vector<uint32_t> zeros(words, 0u);
        D3D11_SUBRESOURCE_DATA init{ zeros.data(), 0u, 0u };
        if (FAILED(device->CreateBuffer(&desc, &init, &buffer)))
            return false;
        D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
        uavDesc.Format = DXGI_FORMAT_UNKNOWN;
        uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        uavDesc.Buffer.NumElements = words;
        if (FAILED(device->CreateUnorderedAccessView(buffer.Get(), &uavDesc, &uav)))
            return false;
        D3D11_BUFFER_DESC stagingDesc = desc;
        stagingDesc.Usage = D3D11_USAGE_STAGING;
        stagingDesc.BindFlags = 0u;
        stagingDesc.MiscFlags = 0u;
        stagingDesc.StructureByteStride = 0u;
        stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        return SUCCEEDED(device->CreateBuffer(&stagingDesc, nullptr, &staging));
    };

    ComPtr<ID3D11Buffer> keys, counts, keysStaging, countsStaging;
    ComPtr<ID3D11UnorderedAccessView> keysUav, countsUav;
    const bool buffersOk = makeBuffer(keys, keysUav, keysStaging) && makeBuffer(counts, countsUav, countsStaging);
    CHECK(ctx, buffersOk);
    if (!buffersOk)
        return;

    ID3D11UnorderedAccessView* uavs[2] = { keysUav.Get(), countsUav.Get() };
    command->CSSetShader(shader.Get(), nullptr, 0u);
    command->CSSetUnorderedAccessViews(0u, 2u, uavs, nullptr);
    command->Dispatch(groups, 1u, 1u);
    ID3D11UnorderedAccessView* nullUavs[2] = {};
    command->CSSetUnorderedAccessViews(0u, 2u, nullUavs, nullptr);
    command->CopyResource(keysStaging.Get(), keys.Get());
    command->CopyResource(countsStaging.Get(), counts.Get());

    D3D11_MAPPED_SUBRESOURCE mappedKeys{}, mappedCounts{};
    const bool mapped = SUCCEEDED(command->Map(keysStaging.Get(), 0u, D3D11_MAP_READ, 0u, &mappedKeys)) &&
                        SUCCEEDED(command->Map(countsStaging.Get(), 0u, D3D11_MAP_READ, 0u, &mappedCounts));
    CHECK(ctx, mapped);
    if (mapped)
        verify(static_cast<const uint32_t*>(mappedKeys.pData), static_cast<const uint32_t*>(mappedCounts.pData));
    if (mappedKeys.pData) command->Unmap(keysStaging.Get(), 0u);
    if (mappedCounts.pData) command->Unmap(countsStaging.Get(), 0u);
#else
    std::fprintf(stdout, "  # test_gi.cpp: no DX11 backend, WARP run skipped\n");
#endif
}

void TestHashInsertCompareExchangeDx11(test::TestContext& ctx)
{
    RunGiUintPair(ctx, MakeHashInsertShader(), kGiHashTableSize, kGiHashThreads / 64u,
                  [&](const uint32_t* keys, const uint32_t* counts) { CheckHashTable(ctx, keys, counts); });
}

// Exercise the actual lookup math on planes of both signs, arbitrary slopes
// and circular arcs. A parallel surface can carry the same encoded normal.
void TestScCachePressure(test::TestContext& ctx)
{
    assets::ShaderAsset cs{};
    cs.debugName = "ScCachePressureCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = R"(#include "radiance_cascades.hlsl"
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint j = id.x;
    const uint keep = ScRetention(3600u, j, 1024u);
    const uint prev = ScRetention(3600u, max(j, 1u) - 1u, 1024u);
    gState[j] = keep >= 1u && keep <= prev && (j > 384u || keep == 3600u) &&
                (j < 768u || keep <= 4u) && ScRetention(1u, j, 1024u) == 1u ? 1u : 0u;
    uint visited = 0u;
    [unroll] for (uint i = 0u; i < SC_MAX_PROBE; ++i)
        visited |= 1u << ScProbeSlot(j, i, 15u);
    gWork[j] = visited;
}
)";
    RunGiUintPair(ctx, cs, 1024u, 16u, [&](const uint32_t* ages, const uint32_t* slots)
    {
        for (uint32_t i = 0; i < 1024u; ++i)
        {
            CHECK_EQ(ctx, ages[i], 1u);
            CHECK_EQ(ctx, slots[i], 65535u);
        }
    });
}

// The sun's two shadows across the fade band at the shadow distance, rounded as
// their textures are (mask 8 bits, far shadow 16 bits) and with a depth that
// differs a little from the material's. Full shadow stays full shadow, however
// strong the sun is: faded before rounding, the two left up to half a step of
// the mask, a bright strip on a wall in the shade.
void TestSunShadowFadeKeepsFullShadow(test::TestContext& ctx)
{
    assets::ShaderAsset cs{};
    cs.debugName = "SunShadowFadeCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = R"(#include "radiance_cascades.hlsl"
#define farPlane 1000.0f
#define viewMatrix float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1)
#include "shadow_csm_lookup.hlsl"
static const float kDistance = 21.5f;
float Sun(float depth, float prepassDepth, bool shaded, float strength)
{
    const float cascades = 1.0f - (shaded ? KromCascadeStrength(float3(0.0f, 0.0f, -prepassDepth), kDistance, strength) : 0.0f);
    const float mask = floor(cascades * 255.0f + 0.5f) / 255.0f;
    const bool traced = KromShadowFadePosition(prepassDepth, kDistance) > -kKromShadowFadeMargin;
    const float farShadow = f16tof32(f32tof16(traced && shaded ? 1.0f - strength : 1.0f));
    return KromFadeSunShadow(mask, farShadow, KromShadowDistanceFade(float3(0.0f, 0.0f, -depth), kDistance));
}
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const float depth = 16.0f + 8.0f * float(id.x) / 1024.0f;
    const float other = depth + ((id.x & 1u) != 0u ? 0.5f : -0.5f);
    // Left over in full shadow, in millionths.
    gState[id.x] = (uint)(max(Sun(depth, depth, true, 1.0f), Sun(depth, other, true, 1.0f)) * 1e6f);
    // Bit 0: lit stays lit; bit 1: half strength stays half (one step of the mask).
    gWork[id.x] = (Sun(depth, other, false, 1.0f) == 1.0f ? 1u : 0u) |
                  (abs(Sun(depth, other, true, 0.5f) - 0.5f) < 1.0f / 255.0f ? 2u : 0u);
}
)";
    RunGiUintPair(ctx, cs, 1024u, 16u, [&](const uint32_t* leak, const uint32_t* other)
    {
        for (uint32_t i = 0; i < 1024u; ++i)
        {
            CHECK_EQ(ctx, leak[i], 0u);
            CHECK_EQ(ctx, other[i], 3u);
        }
    });
}

// Two equal-distance lamps contribute in a 1:3 ratio. Stub only the random
// draw and visibility query so this exercises the production sampling code.
void TestScLocalLightChoice(test::TestContext& ctx)
{
    assets::ShaderAsset cs{};
    cs.debugName = "ScLocalLightChoiceCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = R"(
RWStructuredBuffer<uint> values : register(u0);
RWStructuredBuffer<uint> queries : register(u1);
struct Lamp { float4 positionWS, directionWS, colorIntensity, params; };
static Lamp lights[4];
static const uint lightCount = 4u, scTlasNodeCount = 1u;
static bool gBvhIgnoreFrontFaces = false;
struct TraceStats { uint rays; };
float ScRandom(inout uint seed) { return (float(seed) + 0.5f) / 64.0f; }
bool TraceAny(float3 p, float3 L, float tMin, float tMax, uint nodes, inout TraceStats stats)
{
    stats.rays += gBvhIgnoreFrontFaces && abs(tMax - 0.999f) < 1e-5f ? 1u : 100u;
    return L.x < 0.0f;
}
#include "surface_cache_lighting.hlsl"
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    [unroll] for (uint i = 0u; i < 4u; ++i)
    {
        lights[i].positionWS = float4(i == 3u ? -0.6f : 0.6f, 0.8f, 0, 1);
        lights[i].directionWS = float4(0, -1, 0, 0);
        lights[i].colorIntensity = float4(1, 1, 1, i == 3u ? 3 : 1);
        lights[i].params = float4(0, 0, 2, 1);
    }
    lights[0].params.w = 0;    // directional
    lights[2].params.z = 0.5f; // outside range
    uint seed = id.x % 64u;
    TraceStats stats = (TraceStats)0;
    const float3 n = float3(0, id.x < 64u ? 1 : -1, 0);
    const float3 e = ScLocalLightsSampled(float3(0, 0, 0), n, seed, stats);
    // 4 * cos(theta) * window = 4 * 0.8 * (15/16)^2.
    values[id.x] = all(abs(e - (id.x < 16u ? 2.8125f : 0.0f)) < 1e-5f) ? 1u : 0u;
    queries[id.x] = gBvhIgnoreFrontFaces ? 100u : stats.rays;
}
)";
    RunGiUintPair(ctx, cs, 128u, 2u, [&](const uint32_t* values, const uint32_t* queries)
    {
        for (uint32_t i = 0u; i < 128u; ++i)
        {
            CHECK_EQ(ctx, values[i], 1u);
            CHECK_EQ(ctx, queries[i], i < 64u ? 1u : 0u);
        }
    });
}

// Sample the shader's ray distribution before folding onto a surface.
// Both equal-area coordinates should explore at least seven of eight
// bands over 16 frames, regardless of spatial phase or frame wrap.
void TestRcRayCoverage(test::TestContext& ctx)
{
    assets::ShaderAsset cs{};
    cs.debugName = "RcRayCoverageCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = R"(#include "radiance_cascades.hlsl"
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 seen = uint2(0u, 0u);
    [unroll] for (uint f = 0u; f < 16u; ++f)
    {
        const float2 uv = RcRayUv(id.x * 7919u, id.x - 8u + f);
        seen |= uint2(1u, 1u) << uint2(uv * 8.0f);
    }
    gState[id.x] = countbits(seen.x);
    gWork[id.x] = countbits(seen.y);
}
)";
    RunGiUintPair(ctx, cs, 1024u, 16u, [&](const uint32_t* azimuth, const uint32_t* elevation)
    {
        for (uint32_t i = 0; i < 1024u; ++i)
        {
            CHECK(ctx, azimuth[i] >= 7u);
            CHECK(ctx, elevation[i] >= 7u);
        }
    });
}

void TestRcSurfaceTaps(test::TestContext& ctx)
{
    assets::ShaderAsset cs{};
    cs.debugName = "RcSurfaceTapsCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = R"(#include "radiance_cascades.hlsl"
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint j = id.x;
    const float size = 0.5f * float(1u << (j & 3u));
    const float3 P = (float3(-11.0f, 4.0f, -7.0f) + frac(float(j) * float3(0.137f, 0.231f, 0.419f))) * size;
    const float3 n = RcDirection(frac(float(j) * float2(0.618034f, 0.141421f)));
    const float3 t = normalize(cross(n, abs(n.y) < 0.9f ? float3(0,1,0) : float3(1,0,0)));
    const uint bucket = ScNormalBucket(n);
    const int3 home = ScCellOf(P, bucket, size);
    float total = 0.0f, local = 0.0f;
    [unroll] for (uint i = 0u; i < 4u; ++i)
    {
        float w;
        const int3 q = ScSurfaceTap(P, n, size, bucket, i, w);
        total += w;
        if (all(q == home)) local += w;
    }
    const float3 m = n * 0.8f + t * 0.6f;
    const uint4 flat = uint4(asuint(P + size * t), ScOctEncode(n));
    const uint4 layer = uint4(asuint(P + size * (t - n * 0.25f)), ScOctEncode(n));
    const uint4 arc = uint4(asuint(P + size * (m - n)), ScOctEncode(m));
    const uint4 opposite = uint4(asuint(P), ScOctEncode(-n));
    gState[j] = abs(total - 1.0f) < 1e-5f && local >= 0.24999f ? 1u : 0u;
    const float4 missing = float4(0, 0, 0, 0);
    const float4 dark = float4(0, 0, 0, 1);
    const float4 lit = float4(1, 2, 3, 0.5f);
    const float4 value = float4(2, 4, 6, 1);
    const bool valid = all(RcResolveLight(missing, missing, 1, 1) == missing) &&
                       all(RcResolveLight(missing, dark, 1, 1) == dark) &&
                       all(RcResolveLight(lit, missing, 1, 1) == value) &&
                       all(RcResolveLight(missing, lit, 1, 1) == value) &&
                       all(RcResolveLight(dark, lit, 0.5f, 1) == float4(1, 2, 3, 1));
    gWork[j] = valid && ScSurfaceWeight(P, n, size, flat) == 1.0f &&
               ScSurfaceWeight(P, n, size, arc) == 1.0f &&
               ScSurfaceWeight(P, n, size, layer) == 0.0f &&
               ScSurfaceWeight(P, n, size, opposite) == 0.0f ? 1u : 0u;
}
)";
    RunGiUintPair(ctx, cs, 1024u, 16u, [&](const uint32_t* grid, const uint32_t* surface)
    {
        for (uint32_t i = 0; i < 1024u; ++i)
        {
            CHECK_EQ(ctx, grid[i], 1u);
            CHECK_EQ(ctx, surface[i], 1u);
        }
    });
}

// Validate the shader's transition for different spacings and all axes.
// The cache must have full remote lighting before it contributes to output.
void TestAdaptiveFarGi(test::TestContext& ctx)
{
    assets::ShaderAsset cs{};
    cs.debugName = "AdaptiveFarGiCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = R"(#include "radiance_cascades.hlsl"
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint i = id.x;
    const float reach = RC_REACH * float(1u << (RC_LODS - 1u)) * (0.25f * float(1u + i / 256u));
    const float x = float(i & 255u) * (1.0f / 200.0f);
    const float d = x * reach;
    const float blend = ScCacheWeight(d, reach);
    const float remote = ScRemoteWeight(d, reach);
    const bool metric = ScProbeDistance(float3(-d, 0, 0)) == d &&
                        ScProbeDistance(float3(0, -0.5f * d, 0)) == d &&
                        ScProbeDistance(float3(0, 0, d)) == d;
    gState[i] = metric && (x > 0.5f || remote == 0.0f) && (blend == 0.0f || remote == 1.0f) &&
                (x < 1.0f || blend == 1.0f) && ScCacheWeight(d, 0.0f) == 0.0f &&
                ScRemoteWeight(d, 0.0f) == 0.0f && blend >= ScCacheWeight(d - reach * 0.005f, reach)
                ? 1u : 0u;
    const uint count = ScDirectPointCount(d, reach, 1024u, 32u, 0.0f);
    gWork[i] = ScDirectPointCount(d, reach, 0u, 32u, 0.0f) == SC_DIRECT_POINTS &&
               ScDirectPointCount(d, reach, 1024u, 32u, SC_CHANGE_EVIDENCE) == SC_DIRECT_POINTS &&
               ScDirectPointCount(d, 0.0f, 1024u, 32u, 0.0f) == SC_DIRECT_POINTS &&
               count > 0u && count <= SC_DIRECT_POINTS && (x < 1.0f || count == SC_DIRECT_POINTS / 2u) &&
               (x > 0.5f || count == SC_DIRECT_POINTS) ? 1u : 0u;
}
)";
    RunGiUintPair(ctx, cs, 1024u, 16u, [&](const uint32_t* weights, const uint32_t* counts)
    {
        for (uint32_t i = 0u; i < 1024u; ++i)
        {
            CHECK_EQ(ctx, weights[i], 1u);
            CHECK_EQ(ctx, counts[i], 1u);
        }
    });
}

// Check the production ray prefix and sphere fold on WARP. Leaf slot 3 has
// two ancestors. Slot 7 is an orphan, e.g. after exhausting a parent pool.
void TestRcRayRanges(test::TestContext& ctx)
{
    assets::ShaderAsset cs{};
    cs.debugName = "RcRayRangesCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = R"(#include "radiance_cascades.hlsl"
[numthreads(1, 1, 1)]
void main()
{
    const uint leaf = RcInfo(0u, 3u);
    const uint parent = RcInfo(1u, 6u);
    const uint above = RcInfo(2u, 1u);
    gWork[leaf + 1u] = 11u;
    gWork[leaf + 2u] = 6u;
    gWork[parent + 1u] = 23u;
    gWork[parent + 2u] = 1u;
    gWork[above + 1u] = 71u;
    gWork[RcInfo(0u, 7u) + 2u] = RC_NONE;
    gState[0] = RcRayOffset(3u);
    gState[1] = RcRayOffset(7u);
    [loop] for (uint i = 0u; i < 128u; ++i)
    {
        const float2 uv = (float2(i & 15u, i >> 4u) + 0.5f) / float2(16, 8);
        float3 d;
        const float2 u = RcFoldRay(uv, float3(0, 1, 0), d);
        gState[2u + i] = d.y > 0 && dot(d, RcDirection(u)) > 0.99999f ? RcBin(0u, 0u, u) : RC_NONE;
    }
    float3 flipped;
    gState[130] = RcFoldRay(float2(0.5f, 0.25f), float3(0, 1, 0), flipped).x == 0.0f ? 1u : 0u;
}
)";
    RunGiUintPair(ctx, cs, 16u + 4u * 6784u, 1u, [&](const uint32_t* results, const uint32_t*)
    {
        CHECK_EQ(ctx, results[0], 105u);
        CHECK_EQ(ctx, results[1], 0u);
        for (uint32_t i = 0u; i < 128u; ++i)
            CHECK_EQ(ctx, results[2u + i], i < 64u ? (7u - i / 16u) * 16u + ((i + 8u) % 16u) : i);
        CHECK_EQ(ctx, results[130], 1u);
    });
}

// Exercise the production sampler and solid-angle PDF. The centre line crosses
// two opposite quadrants of a thin box. Missing either PDF term biases MIS.
void TestRcEmitterSampling(test::TestContext& ctx)
{
    assets::ShaderAsset cs{};
    cs.debugName = "RcEmitterSamplingCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = R"(#include "radiance_cascades.hlsl"
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    RcEmitter e = (RcEmitter)0;
    e.axis[0] = float3(1,0,0);
    e.axis[1] = float3(0,1,0);
    e.axis[2] = float3(0,0,0.125f);
    e.area = 10.0f;
    RcProposal p;
    p.axis = 2u;
    p.mass = float4(7,1,7,1) / 16.0f;
    const float3 u = float3(0.9f, (float(id.x) + 0.5f) / 256.0f, 0.5f);
    uint quadrant;
    float3 original;
    const float3 pos = RcSampleBox(e, u, p, quadrant, original);
    gState[id.x] = quadrant | (RcQuadrant(0.5f + 0.5f * pos.xy) << 4u);
    const float3 o = float3(-2,0.5f,-2);
    const float3 d = normalize(float3(1,0,1));
    const float guided = RcBoxPdf(e, o, d, p);
    p.axis = 3u;
    const float3 plain = RcSampleBox(e, u, p, quadrant, original);
    const float pdf = RcBoxPdf(e, o, d, p);
    gWork[id.x] = all(plain == original) ? asuint(guided / pdf) : 0u;
}
)";
    RunGiUintPair(ctx, cs, 256u, 4u, [&](const uint32_t* quadrants, const uint32_t* ratios)
    {
        uint32_t counts[4] = {};
        for (uint32_t i = 0; i < 256u; ++i)
        {
            CHECK_EQ(ctx, quadrants[i] & 15u, quadrants[i] >> 4u);
            ++counts[quadrants[i] & 3u];
            float ratio;
            std::memcpy(&ratio, &ratios[i], sizeof(ratio));
            const float expected = (1.75f * 15.f * 15.f + 0.25f * 17.f * 17.f) / (15.f * 15.f + 17.f * 17.f);
            CHECK(ctx, std::abs(ratio - expected) < 1e-5f);
        }
        CHECK_EQ(ctx, counts[0], 112u);
        CHECK_EQ(ctx, counts[1], 16u);
        CHECK_EQ(ctx, counts[2], 112u);
        CHECK_EQ(ctx, counts[3], 16u);
    });
}

void TestRadianceCascadesCalm(test::TestContext& ctx)
{
    using Calm = engine::renderer::addons::radiance_cascades::RadianceCascadesCalm;
    constexpr float dt = 0.01f, fast = 0.1f, slow = 0.3f;
    // One probe as the shader keeps it: a weighted sum, one unit of rays per frame.
    const auto follow = [&](Calm calm, float slowTime, uint32_t settle, uint32_t frames)
    {
        float light = 0.f, weight = 0.f;
        const auto step = [&](uint64_t scene, float target)
        {
            const float old = weight * calm.Decay(scene, dt, fast, slowTime);
            weight = old + 1.f;
            light = (light * old + target) / weight;
        };
        for (uint32_t i = 0; i < settle; ++i) step(1u, 0.f);
        for (uint32_t i = 0; i < frames; ++i) step(2u + i, 1.f);   // moves in every frame
        return light;
    };
    // A change after a long rest arrives as fast as with the short time alone.
    for (uint32_t frames : { 1u, 5u, 10u, 30u })
        CHECK(ctx, std::abs(follow({}, slow, 1000u, frames) - follow({}, fast, 1000u, frames)) < 0.03f);

    Calm calm;
    const float quick = std::exp(-dt / fast), long_ = std::exp(-dt / slow);
    for (uint32_t i = 0; i < 45u; ++i)
        CHECK(ctx, calm.Decay(7u, dt, fast, slow) == quick);
    for (uint32_t i = 0; i < 10u; ++i) (void)calm.Decay(7u, dt, fast, slow);
    CHECK(ctx, calm.Decay(7u, dt, fast, slow) == long_);
    CHECK(ctx, std::abs(calm.Decay(8u, dt, fast, slow) - quick * fast / slow) < 1e-6f);
    CHECK(ctx, calm.Decay(8u, dt, fast, slow) == quick);
    // Without a longer time nothing changes.
    calm = {};
    for (uint32_t i = 0; i < 200u; ++i)
        CHECK(ctx, calm.Decay(7u, dt, fast, 0.f) == quick);
}

void TestGatherRegistration(test::TestContext& ctx)
{
    namespace sc = engine::renderer::addons::surface_cache;
    struct Provider final : sc::ISurfaceCacheGather
    {
        bool ready = true;
        bool enabled = false;
        int resets = 0;
        void SetEnabled(bool value) override { enabled = value; }
        void ResetHistory() override { ++resets; }
        bool IsActive() const noexcept override { return ready; }
        void BuildGather(const PassBuildContext&, const std::string&) const override {}
    };
    sc::SurfaceCacheGpuResources cache;
    auto first = std::make_shared<Provider>();
    auto second = std::make_shared<Provider>();
    auto view = std::make_shared<sc::SurfaceCacheViewState>();
    cache.views[{}] = view;
    CHECK(ctx, !cache.RegisterGather("", first));
    CHECK(ctx, !cache.RegisterGather("screen_probes", first));
    CHECK(ctx, !cache.RegisterGather("first", nullptr));
    CHECK(ctx, cache.RegisterGather("first", first, true));
    CHECK(ctx, !cache.RegisterGather("first", second));
    CHECK(ctx, !cache.RegisterGather("alias", first));
    CHECK(ctx, cache.RegisterGather("second", second));
    CHECK(ctx, cache.SelectedGather() == first.get() && sc::ExternalGatherActive(cache));
    view->historyValid = true;
    cache.RequestGather("missing");
    CHECK(ctx, cache.SelectedGatherId() == "first");
    CHECK(ctx, cache.GatherIds() == (std::vector<std::string>{"screen_probes", "first", "second"}));
    cache.RequestGather("first");
    CHECK(ctx, view->historyValid);
    cache.settings.enabled = cache.settings.apply = cache.supported = true;
    cache.TickGather();
    CHECK(ctx, first->enabled);
    const auto revision = cache.GatherRevision();
    cache.RequestGather("second");
    CHECK(ctx, !first->enabled && cache.GatherRevision() != revision);
    CHECK(ctx, second->resets == 1);
    cache.TickGather();
    CHECK(ctx, second->enabled);
    CHECK(ctx, !view->historyValid);
    second->ready = false;
    CHECK(ctx, !sc::ExternalGatherActive(cache));
    CHECK(ctx, !cache.UnregisterGather("second", *first));
    CHECK(ctx, cache.UnregisterGather("first", *first));
    CHECK(ctx, cache.SelectedGather() == second.get());
    CHECK(ctx, cache.UnregisterGather("second", *second));
    CHECK(ctx, !cache.SelectedGather());
    CHECK(ctx, cache.SelectedGatherId() == "screen_probes");
    CHECK(ctx, cache.RegisterGather("second", second));
    CHECK(ctx, cache.SelectedGather() == second.get());
    cache.RequestGather("screen_probes");
    CHECK(ctx, cache.RegisterGather("first", first, true));
    CHECK(ctx, !cache.SelectedGather());
    cache.RequestGather("first");
    CHECK(ctx, cache.SelectedGather() == first.get());
}

void TestSurfaceCacheReuse(test::TestContext& ctx)
{
    using Reuse = engine::renderer::addons::surface_cache::SurfaceCacheReuse;
    Reuse state;
    Reuse::Inputs inputs{};
    inputs.width = 1280u;
    inputs.height = 720u;
    inputs.smoothing = 0.1f;
    uint32_t frame = 0u;
    Vec3 eye{};
    const auto step = [&](bool eligible = true)
    {
        state.Plan(inputs, ++frame, eligible, eye, 0.125f);
    };
    const auto full = [&] { return state.updateGrid && state.updateProbes; };
    const auto settle = [&]
    {
        state = {};
        bool warming = true;
        for (uint32_t i = 0; i < Reuse::kWarmup; ++i)
        {
            step();
            warming = warming && full();
        }
        CHECK(ctx, warming);
        step();
        CHECK(ctx, state.updateGrid && !state.updateProbes);
    };
    settle();
    for (uint32_t cycle = 0; cycle < 3u; ++cycle)
    {
        step();
        CHECK(ctx, !state.updateGrid && state.updateProbes);
        for (uint32_t i = 2; i < Reuse::kPeriod; ++i)
        {
            step();
            CHECK(ctx, !state.updateGrid && !state.updateProbes);
        }
        step();
        CHECK(ctx, state.updateGrid && !state.updateProbes);
    }
    const auto invalidate = [&](auto change)
    {
        settle();
        step();
        change();
        step();
        CHECK(ctx, full());
    };
    invalidate([&] { ++inputs.instances; });
    invalidate([&] { ++inputs.materials; });
    invalidate([&] { inputs.lights[0] = std::byte{1}; });
    invalidate([&] { ++inputs.irradiance; });
    invalidate([&] { ++inputs.width; });
    invalidate([&] { ++inputs.settings.rayBudget; });
    invalidate([&] { inputs.camera.projection[0] = 2.f; });
    invalidate([&] { inputs.camera.orientation[1] = 0.1f; });
    invalidate([&] { ++frame; });
    invalidate([&] { eye.y += 0.07f; });
    settle();
    step(false);
    CHECK(ctx, full());
    settle();
    for (int i = 0; i < 3; ++i)
    {
        eye.x += 0.04f;
        step();
        CHECK(ctx, !state.updateGrid);
    }
    eye.x += 0.04f; // combined motion crosses the grid's limit
    step();
    CHECK(ctx, full());
}

// What the radiance cascades do per frame: at full rate, in a resting scene, and in
// the fast mode while something moves.
void TestRadianceCascadesPhases(test::TestContext& ctx)
{
    namespace rc = engine::renderer::addons::radiance_cascades;
    using Res = rc::RadianceCascadesResources;
    using Phase = Res::Phase;
    // As TraceProbes: a phase that does not publish leaves work behind.
    const auto after = [](Phase p)
    { return p == Phase::Rays ? Phase::Accumulate : p == Phase::Accumulate ? Phase::Merge : Phase::Full; };
    // Off, or without probes to show: everything in every frame, whatever is pending.
    for (const Phase pending : { Phase::Full, Phase::Accumulate, Phase::Merge })
    {
        CHECK(ctx, Res::NextPhase(true, false, true, false, pending) == Phase::Full);
        CHECK(ctx, Res::NextPhase(false, false, true, true, pending) == Phase::Full);
        CHECK(ctx, Res::NextPhase(false, true, true, true, pending) == Phase::Full);
    }
    // Fast: rays, then the rest, so new probes every second frame.
    Phase pending = Phase::Full;
    for (uint32_t i = 0u; i < 6u; ++i)
    {
        const Phase p = Res::NextPhase(true, false, true, true, pending);
        CHECK(ctx, p == (i % 2u == 0u ? Phase::Rays : Phase::Finish));
        pending = after(p);
    }
    // A camera cut between the two drops the work begun.
    pending = after(Res::NextPhase(true, false, true, true, Phase::Full));
    CHECK(ctx, Res::NextPhase(true, false, true, false, pending) == Phase::Full);
    // The scene comes to rest in between: the work begun is finished first, with
    // and without the fast mode as before.
    for (const bool spread : { false, true })
    {
        CHECK(ctx, Res::NextPhase(true, true, false, spread, Phase::Accumulate) == Phase::Accumulate);
        CHECK(ctx, Res::NextPhase(true, true, false, spread, Phase::Merge) == Phase::Merge);
        CHECK(ctx, Res::NextPhase(true, true, false, spread, Phase::Full) == Phase::Skip);
        CHECK(ctx, Res::NextPhase(true, true, true, spread, Phase::Full) == Phase::Rays);
    }
    // And it moves again after the accumulation: the merge is all that is left.
    CHECK(ctx, Res::NextPhase(true, false, true, true, Phase::Merge) == Phase::Merge);

    const float origin[3] = { 10.f, 2.f, -4.f }, ahead[3] = { 0.f, 0.f, 1.f };
    const auto sees = [&](float dx, float dy, float degrees)
    {
        const float camera[3] = { origin[0] + dx, origin[1] + dy, origin[2] };
        const float a = degrees * 3.14159265f / 180.f;
        const float forward[3] = { std::sin(a), 0.f, std::cos(a) };
        return rc::RadianceCascadesSeesProbes(camera, forward, origin, ahead, 0.25f);
    };
    CHECK(ctx, sees(0.f, 0.f, 0.f));
    CHECK(ctx, sees(0.6f, 0.f, 6.f));
    CHECK(ctx, !sees(0.8f, 0.f, 0.f));    // 2.8 probe distances
    CHECK(ctx, !sees(0.f, 0.4f, 0.f));    // height counts twice
    CHECK(ctx, !sees(0.f, 0.f, 10.f));
    CHECK(ctx, !sees(0.f, 0.f, 180.f));

    engine::renderer::addons::surface_cache::SurfaceCacheSettings settings;
    CHECK(ctx, !settings.fast);
    CHECK_EQ(ctx, settings.FrameRays(), settings.rayBudget);
    settings.fast = true;
    CHECK_EQ(ctx, settings.FrameRays(), settings.rayBudget / 2u);
    settings.rayBudget = 1u;
    CHECK_EQ(ctx, settings.FrameRays(), 1u);
}

void TestCacheLightChanges(test::TestContext& ctx)
{
    namespace sc = engine::renderer::addons::surface_cache;
    using Change = sc::CacheLightChange;
    using Lights = sc::CacheLights;
    engine::addons::lighting::LightingFrameData f;
    Lights::Light sun{};
    sun.entity = EntityID(1u);
    sun.type = Lights::Type::Directional;
    sun.color = Vec3(1.f);
    sun.directionWorld = { 0.f, -1.f, 0.f };
    auto point = sun;
    point.entity = EntityID(2u);
    point.type = Lights::Type::Point;
    point.positionWorld = { 10.f, 2.f, 3.f };
    point.range = 4.f;
    f.lights = { sun, point };
    const auto both = Lights::Capture(&f);
    const auto diff = [&] { return Change::Compare(both, Lights::Capture(&f)); };
    CHECK(ctx, diff().mode == Change::None);
    std::swap(f.lights[0], f.lights[1]);
    f.lights[0].directionWorld.x = 1.f; // irrelevant for points
    f.lights[1].positionWorld.x = 1.f;  // irrelevant for directional lights
    CHECK(ctx, diff().mode == Change::None);
    f.lights[0].positionWorld.x += 0.1f;
    CHECK(ctx, diff().mode == Change::Gradual);
    f.lights[0].positionWorld.x = -20.f;
    auto d = diff();
    CHECK(ctx, d.mode == Change::Abrupt);
    CHECK_EQ(ctx, d.oldArea.xyzr[0], 10.f);
    CHECK_EQ(ctx, d.newArea.xyzr[0], -20.f);
    f.lights[0].intensity = 0.f;
    d = diff();
    CHECK(ctx, d.mode == Change::Abrupt);
    CHECK_EQ(ctx, d.oldArea.xyzr[3], 4.f);
    CHECK_EQ(ctx, d.newArea.xyzr[3], 0.f);
    f.lights.clear();
    CHECK(ctx, diff().mode == Change::Unlit && diff().oldArea.xyzr[3] < 0.f);
    point.type = Lights::Type::Spot;
    f.lights = { point };
    const auto spot = Lights::Capture(&f);
    f.lights[0].spotOuter += 0.01f;
    CHECK(ctx, Change::Compare(spot, Lights::Capture(&f)).mode == Change::Gradual);
    f.lights[0].type = Lights::Type::Area;
    f.lights[0].packedBeam = float((201u << 14u) | 200u);
    const auto doors = Lights::Capture(&f);
    f.lights[0].packedBeam = float((202u << 14u) | 201u);
    CHECK(ctx, Change::Compare(doors, Lights::Capture(&f)).mode == Change::Gradual);
    f.lights[0].packedBeam = 0.1f;
    CHECK(ctx, Change::Compare(doors, Lights::Capture(&f)).mode == Change::Abrupt);
    f.lights.resize(engine::addons::lighting::kMaxLightsPerFrame);
    for (auto& light : f.lights)
        light.intensity = 0.f;
    f.lights.push_back(sun);
    CHECK_EQ(ctx, Lights::Capture(&f).count, 0u);
}

void TestMaterialGraphLightAnimated(test::TestContext& ctx)
{
    using engine::renderer::MaterialGraphLightAnimated;
    engine::renderer::MaterialGraphValues g{};
    CHECK(ctx, !MaterialGraphLightAnimated(g));
    g.outputs = { 2.f, -1.f, 3.f, 0.f };
    g.nodes[0] = { 0.f, 1.f, 0.f, 12.f };              // time
    g.nodes[1] = { 0.f, 0.f, 32.f * 32.f, 1.f };       // texture, scroll linked to the time
    g.nodes[2] = { 2.f, 1.f, 1.f, 3.f };               // sample * constant
    CHECK(ctx, !MaterialGraphLightAnimated(g));
    g.nodes[2].x = 2.f + 32.f;                         // sample * time
    CHECK(ctx, MaterialGraphLightAnimated(g));
    g.outputs = { 1.f, -1.f, 3.f, 0.f };
    CHECK(ctx, !MaterialGraphLightAnimated(g));
    g.outputs.y = 2.f;
    CHECK(ctx, MaterialGraphLightAnimated(g));
    g.outputs.y = -1.f;
    g.outputs.w = 3.f;                                 // metallic: instruction 2
    CHECK(ctx, MaterialGraphLightAnimated(g));
}

// The light a material reflects follows its graph, not the factors the graph
// replaces. Runs the real kernel on a red and blue checker.
void TestScMaterialGraph(test::TestContext& ctx)
{
    namespace sc = engine::renderer::addons::surface_cache;
    assets::ShaderAsset cs{};
    cs.debugName = "ScMaterialCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = sc::kCacheKernelHlsl[sc::SurfaceCacheGpuResources::kMaterial];
#if defined(_WIN32)
    constexpr auto target = assets::ShaderTargetProfile::DirectX11_SM5;
#else
    constexpr auto target = assets::ShaderTargetProfile::Vulkan_SPIRV;
#endif
    assets::CompiledShaderArtifact compiled{};
    std::string error;
    const bool ok = ShaderCompiler::CompileForTarget(cs, target, compiled, &error);
    if (!ok)
        std::fprintf(stderr, "test_gi.cpp: %s\n", error.c_str());
    CHECK(ctx, ok && !compiled.bytecode.empty());
    if (!ok || compiled.bytecode.empty())
        return;
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> command;
    ComPtr<ID3D11ComputeShader> shader;
    bool ready = SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                             D3D11_SDK_VERSION, &device, nullptr, &command)) &&
                 SUCCEEDED(device->CreateComputeShader(compiled.bytecode.data(), compiled.bytecode.size(), nullptr, &shader));
    // 16 x 16 texels in blocks of 8: red, blue / blue, red; one mip.
    std::array<uint32_t, 256> texels{};
    for (uint32_t i = 0u; i < 256u; ++i)
        texels[i] = ((i % 16u) / 8u + i / 128u) % 2u ? 0xffff0000u : 0xff0000ffu;
    D3D11_TEXTURE2D_DESC td{ 16u, 16u, 1u, 1u, DXGI_FORMAT_R8G8B8A8_UNORM, { 1u, 0u }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0u, 0u };
    D3D11_SUBRESOURCE_DATA pixels{ texels.data(), 64u, 0u };
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> srv;
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> sampler;
    D3D11_BUFFER_DESC cd{ sizeof(sc::SurfaceCacheMaterialConstants), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0u, 0u, 0u };
    D3D11_BUFFER_DESC bd{ 32u, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0u, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16u };
    D3D11_BUFFER_DESC rd{ 32u, D3D11_USAGE_STAGING, 0u, D3D11_CPU_ACCESS_READ, 0u, 0u };
    ComPtr<ID3D11Buffer> cb, frame, out, read;
    ComPtr<ID3D11UnorderedAccessView> uav;
    ready = ready && SUCCEEDED(device->CreateTexture2D(&td, &pixels, &texture)) &&
            SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &srv)) &&
            SUCCEEDED(device->CreateSamplerState(&sd, &sampler)) && SUCCEEDED(device->CreateBuffer(&cd, nullptr, &cb)) &&
            SUCCEEDED(device->CreateBuffer(&bd, nullptr, &out)) && SUCCEEDED(device->CreateBuffer(&rd, nullptr, &read)) &&
            SUCCEEDED(device->CreateUnorderedAccessView(out.Get(), nullptr, &uav));
    // PerFrame up to timeData (x = 0.5); the kernel reads nothing behind it.
    std::vector<float> frameData(1024u, 0.f);
    frameData[offsetof(engine::renderer::FrameConstants, timeData) / sizeof(float)] = 0.5f;
    D3D11_BUFFER_DESC fd = cd;
    fd.ByteWidth = 4096u;
    D3D11_SUBRESOURCE_DATA fi{ frameData.data(), 0u, 0u };
    ready = ready && SUCCEEDED(device->CreateBuffer(&fd, &fi, &frame));
    CHECK(ctx, ready);
    if (!ready)
        return;
    const auto run = [&](const sc::SurfaceCacheMaterialConstants& c, UINT slot)
    {
        std::array<float, 8> result{};
        command->UpdateSubresource(cb.Get(), 0u, nullptr, &c, 0u, 0u);
        command->CSSetShader(shader.Get(), nullptr, 0u);
        command->CSSetConstantBuffers(0u, 1u, frame.GetAddressOf());
        command->CSSetConstantBuffers(3u, 1u, cb.GetAddressOf());
        command->CSSetSamplers(0u, 1u, sampler.GetAddressOf());
        command->CSSetShaderResources(slot, 1u, srv.GetAddressOf());
        command->CSSetUnorderedAccessViews(0u, 1u, uav.GetAddressOf(), nullptr);
        command->Dispatch(1u, 1u, 1u);
        command->ClearState();
        command->CopyResource(read.Get(), out.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        const bool mapped = SUCCEEDED(command->Map(read.Get(), 0u, D3D11_MAP_READ, 0u, &map));
        CHECK(ctx, mapped);
        if (mapped)
        {
            std::memcpy(result.data(), map.pData, sizeof(result));
            command->Unmap(read.Get(), 0u);
        }
        return result;
    };
    const auto near3 = [&](const float* v, float r, float g, float b) {
        CHECK(ctx, std::abs(v[0] - r) < 0.01f);
        CHECK(ctx, std::abs(v[1] - g) < 0.01f);
        CHECK(ctx, std::abs(v[2] - b) < 0.01f);
    };
    sc::SurfaceCacheMaterialConstants c{};
    c.materialSpecular = 0.f;
    c.albedoFactor[0] = 0.4f;
    c.albedoFactor[2] = 0.f;
    const auto node = [&](int i, float x, float y, float z, float w) {
        const float v[4] = { x, y, z, w };
        std::copy_n(v, 4u, c.graphNodes[i]);
    };
    // No graph: the factor, alone and times the bound map.
    near3(run(c, 8u).data(), 0.4f, 0.99f, 0.f);
    c.albedoFactor[3] = 1.f;
    near3(run(c, 8u).data(), 0.2f, 0.f, 0.f);
    c.albedoFactor[3] = 0.f;
    // One texture: every slot, at several scales, one that lands on the same
    // texture coordinate at all 64 points included.
    c.graphOutputs[0] = 0.f;
    c.graphOutputs[2] = 1.f;
    const UINT slots[4] = { 13u, 9u, 16u, 17u };
    for (int s = 0; s < 4; ++s)
        for (const float scale : { 1.f, 3.f, 8.f, 16.f })
        {
            node(0, static_cast<float>(s), 0.f, 0.f, 1.f);
            c.graphUV[s * 2][0] = c.graphUV[s * 2][1] = scale;
            const auto r = run(c, slots[s]);
            // At 8 and 16 one mip is left to blur with: without a chain the
            // points may agree, but the colours stay those of the texture.
            CHECK(ctx, r[1] < 0.01f);
            if (scale < 8.f)
                near3(r.data(), 0.5f, 0.f, 0.5f);
        }
    // Metallic from the graph (1), emission from the graph times the factor.
    node(0, 0.2f, 0.4f, 0.6f, 0.f);
    node(1, 1.f, 1.f, 1.f, 0.f);
    c.graphOutputs[1] = 0.f;
    c.graphOutputs[2] = 2.f;
    c.graphOutputs[3] = 2.f;
    c.emissionFactor[0] = c.emissionFactor[1] = c.emissionFactor[2] = 5.f;
    auto r = run(c, 13u);
    near3(r.data(), 0.09f, 0.18f, 0.27f);
    near3(r.data() + 4, 1.f, 2.f, 3.f);
    // Time as the colour; the world position repeats over the averaged extent.
    c.graphOutputs[1] = -1.f;
    c.graphOutputs[3] = 0.f;
    c.graphOutputs[2] = 1.f;
    node(0, 0.f, 1.f, 0.f, 12.f);
    near3(run(c, 13u).data(), 0.5f, 0.5f, 0.5f);
    // Texture over each world plane.
    c.graphOutputs[0] = 1.f;
    c.graphOutputs[2] = 2.f;
    c.graphUV[0][0] = c.graphUV[0][1] = 1.f;
    node(1, 0.f, 1.f, 0.f, 1.f);
    for (int plane = 0; plane < 3; ++plane)
    {
        node(0, 1.f / 64.f, static_cast<float>(plane), 0.f, 14.f);
        near3(run(c, 13u).data(), 0.5f, 0.f, 0.5f);
    }
#endif
}

// A wall can separate two hits with identical cache keys. Exercise all
// scales and normal buckets, including an obstruction away from the receiver.
void TestScPartition(test::TestContext& ctx)
{
    assets::ShaderAsset cs{};
    cs.debugName = "ScPartitionCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = R"(#include "surface_cache_update.hlsl"
[numthreads(24, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint level = id.x / 6u;
    const uint bucket = id.x % 6u;
    const uint axis = bucket / 2u;
    const float3 a = float3(axis == 0u, axis == 1u, axis == 2u);
    const float3 n = normalize(a.yzx + a.zxy) * ((bucket & 1u) ? -1.0f : 1.0f);
    const float size = 0.5f * exp2((float)level);
    const float3 origin = float3(-3.5f, 4.5f, -0.5f) * size;
    const float3 nearP = origin + n * (0.25f * size);
    const float3 farP = origin - n * (0.25f * size);
    const int3 q = ScCellOf(nearP, bucket, size);
    const ScKey other = ScPartitionKey(q, level, bucket, n);
    uint flags = 0u;
    if (all(q == ScCellOf(farP, bucket, size))) flags |= 1u;
    if (ScNeedsSegment(0.0f, n, farP - origin, bucket, 0u, true)) flags |= 2u;
    if (!ScNeedsSegment(0.0f, n, nearP - origin, bucket, 0xffffu, true)) flags |= 4u;
    uint evidence = ScOcclusionHistory(0xffffu, 1u << ScQuadrant(origin - nearP, bucket));
    if (ScNeedsSegment(0.0f, -n, farP - origin, bucket, evidence, true)) flags |= 128u;
    if (ScPartitionKey(q, level, bucket, -n).key == other.key) flags |= 256u;
    if (ScNeedsSegment(0.0f, n, nearP - origin, bucket, evidence, true)) flags |= 8u;
    [unroll] for (uint frame = 0u; frame < 3u; ++frame)
        evidence = ScOcclusionHistory(evidence, 0u);
    if (ScNeedsSegment(0.0f, n, nearP - origin, bucket, evidence, true)) flags |= 16u;
    if (!ScNeedsSegment(0.0f, n, nearP - origin, bucket, ScOcclusionHistory(evidence, 0u), true)) flags |= 32u;
    bool distinct = true;
    [unroll] for (uint l = 0u; l <= SC_MAX_LEVEL; ++l)
    {
        if (other.key == ScMakeKeyAt(q, l, bucket).key) distinct = false;
        if (l != level && other.key == ScPartitionKey(q, l, bucket, n).key) distinct = false;
    }
    if (distinct) flags |= 64u;
    gCellKeys[id.x] = flags;
}
)";
    RunGiUintPair(ctx, cs, 24u, 1u, [&](const uint32_t* result, const uint32_t*)
    {
        for (uint32_t i = 0; i < 24u; ++i)
            CHECK_EQ(ctx, result[i], 127u);
    });
}

// Run the trace kernel's actual allocation helpers. Exercise a saturated
// list, both parities of the pending queue and a partial final packet.
void TestScRayDistribution(test::TestContext& ctx)
{
    assets::ShaderAsset cs{};
    cs.debugName = "ScRayDistributionCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = R"(#define SC_GROUP_CELL_RAYS 1
#include "surface_cache_update.hlsl"
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const uint r = id.x;
    const uint2 full = ScRaySplit(119808u, 4344u, 879u, 32u);
    if (r == 0u)
    {
        gCellKeys[0] = full.x;
        gCellKeys[1] = full.y;
        const uint2 spare = ScRaySplit(119808u, 3433u, 864u, 32u);
        gCellKeys[2] = spare.x;
        gCellKeys[3] = spare.y;
        gCellKeys[4] = ScRaySplit(119808u, 5000u, 0u, 32u).x;
        gCellKeys[5] = ScRaySplit(119808u, 0u, 32u, 32u).y;
    }
    // At higher pressure the visible gap rotates, leaving room for
    // pending resolves. No cell may exceed 32 samples or miss both frames.
    const uint2 crowded = ScRaySplit(1920u, 72u, 7u, 32u);
    // Each logical ID must still occur exactly once, including the final
    // short row. Pending rays in this saturated case stay contiguous.
    const uint mapped = ScDispatchRay(r, crowded.x, 72u, 7u, 32u);
    // Complete hit allocations must also keep their original sequence.
    // 48 visible cells and 48 hit cells consume 1536 + 384 rays.
    const uint2 exact = ScRaySplit(1920u, 48u, 48u, 32u);
    const uint expected = r < 1536u ? (r % 32u) * 48u + r / 32u : r;
    if (ScDispatchRay(r, exact.x, 48u, 48u, 32u) != expected)
        InterlockedAdd(gCellKeys[6], 1u);
    InterlockedAdd(gCellKeys[712u + min(mapped, 1920u)], 1u);
    [unroll] for (uint j = 0u; j < 2u; ++j)
    {
        const uint ix = ScRayListIndex(mapped, j + 1u, 72u, 7u, 32u, crowded);
        InterlockedAdd(gCellKeys[552u + j * 80u + min(ix, 79u)], 1u);
    }
    // 1920 rays, 60 visible, 7 hit cells. The reserve of 15 rays
    // should cover two hit cells at a time and wrap after the seventh.
    const uint2 small = ScRaySplit(1920u, 60u, 7u, 32u);
    if (r >= small.x + small.y)
        return;
    [unroll] for (uint frame = 2u; frame < 10u; ++frame)
    {
        const uint ix = ScRayListIndex(r, frame, 60u, 7u, 32u, small);
        InterlockedAdd(gCellKeys[8u + (frame - 2u) * 68u + min(ix, 67u)], 1u);
    }
}
)";
    RunGiUintPair(ctx, cs, 8u + 8u * 68u + 2u * 80u + 1921u, 30u, [&](const uint32_t* result, const uint32_t*)
    {
        for (uint32_t r = 0; r < 1920u; ++r)
            CHECK_EQ(ctx, result[712u + r], 1u);
        CHECK_EQ(ctx, result[712u + 1920u], 0u);
        CHECK_EQ(ctx, result[0] + result[1], 119808u);
        CHECK_EQ(ctx, result[1], 936u);
        CHECK_EQ(ctx, result[2], 3433u * 32u);
        CHECK_EQ(ctx, result[3], 864u * 8u);
        CHECK_EQ(ctx, result[4], 119808u);
        CHECK_EQ(ctx, result[5], 256u);
        CHECK_EQ(ctx, result[6], 0u);
        uint32_t seen[2]{};
        for (uint32_t i = 0u; i < 8u; ++i)
        {
            const uint32_t* counts = result + 8u + i * 68u;
            uint32_t sum = 0u, hits = 0u, resolved = 0u;
            for (uint32_t j = 0u; j < 60u; ++j)
            {
                CHECK(ctx, counts[j] == 31u || counts[j] == 32u);
                sum += counts[j];
            }
            for (uint32_t j = 0u; j < 7u; ++j)
            {
                const uint32_t n = counts[60u + j];
                CHECK(ctx, n <= 8u);
                hits += n;
                if (n > 0u)
                {
                    ++resolved;
                    seen[i % 2u] |= 1u << j;
                }
            }
            CHECK_EQ(ctx, sum + hits, 1920u);
            CHECK_EQ(ctx, hits, 15u);
            CHECK_EQ(ctx, resolved, 2u);
            CHECK_EQ(ctx, counts[67], 0u);
        }
        CHECK_EQ(ctx, seen[0], 127u);
        CHECK_EQ(ctx, seen[1], 127u);
        const uint32_t* first = result + 8u + 8u * 68u;
        uint32_t refreshed = 0u;
        for (uint32_t j = 0u; j < 72u; ++j)
        {
            CHECK(ctx, first[j] <= 32u && first[j + 80u] <= 32u);
            CHECK(ctx, first[j] + first[j + 80u] > 0u);
            refreshed += first[j] > 0u ? 1u : 0u;
        }
        CHECK_EQ(ctx, refreshed, 63u);
        CHECK_EQ(ctx, first[79], 0u);
        CHECK_EQ(ctx, first[159], 0u);
    });
}

// Exercise the two LOD links, depth and both modes at the scratch limit.
void TestRcRayStorage(test::TestContext& ctx)
{
    assets::ShaderAsset cs{};
    cs.debugName = "RcRayStorageCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = R"(#include "radiance_cascades.hlsl"
[numthreads(1, 1, 1)]
void main()
{
    const uint capacity = (RC_PROBE_SUMS - RC_BINS) / RC_RECORD_WORDS;
    gState[0] = RcRecordsFit(uint2(1u, capacity)) && !RcRecordsFit(uint2(1u, capacity + 1u)) &&
                RcRecord(capacity - 1u) + RC_RECORD_WORDS <= RC_PROBE_SUMS ? 1u : 0u;
    gState[1] = RcRecordsFit(uint2(1280,720)) && !RcRecordsFit(uint2(1920,1080)) ? 1u : 0u;
    uint flags = 0u;
    [unroll] for (uint i = 0u; i < 8u; ++i)
        flags |= RcContribution(i, i % 3u != 0u, i % 3u == 1u);
    const uint info = (flags << 16u) | 65500u;
    bool ok = (info & 65535u) == 65500u;
    [unroll] for (uint j = 0u; j < 8u; ++j)
        ok = ok && RcContributionKind(info, j) == j % 3u;
    gState[2] = ok ? 1u : 0u;
    // Exact representable powers, exponent rollover, zero and clamp.
    gState[3] = ScPackRgb9e5(float3(0,0,0));
    gState[4] = ScPackRgb9e5(float3(1,0,0));
    gState[5] = ScPackRgb9e5(float3(511.5f/512.0f,0,0));
    gState[6] = ScPackRgb9e5(float3(99999,0,0));
    gState[7] = all(ScUnpackRgb9e5(ScPackRgb9e5(float3(1,0.5f,0.25f))) == float3(1,0.5f,0.25f)) ? 1u : 0u;
    // Check every texel at the last probe of each cascade, including row wraps.
    bool layout = true;
    [loop] for (uint c = 0u; c < RC_CASCADES; ++c)
    {
        const uint slot = RC_POOL[c] - 1u;
        const uint2 side = RcSides(c);
        const uint count = side.x * side.y;
        [loop] for (uint d = 0u; d < count; ++d)
        {
            const uint bin = slot * count + d;
            const uint2 xy = RcDirectionTexel(RcBinDirection(bin, c), c);
            layout = layout && RcBinSlot(bin, c) == slot && all(xy < side) && xy.y * side.x + xy.x == d;
        }
    }
    gState[8] = layout ? 1u : 0u;
}
)";
    RunGiUintPair(ctx, cs, 9u, 1u, [&](const uint32_t* result, const uint32_t*)
    {
        CHECK_EQ(ctx, result[8], 1u);
        CHECK_EQ(ctx, result[0], 1u);
        CHECK_EQ(ctx, result[1], 1u);
        CHECK_EQ(ctx, result[2], 1u);
        CHECK_EQ(ctx, result[3], 0u);
        CHECK_EQ(ctx, result[4], (16u << 27u) | 256u);
        CHECK_EQ(ctx, result[5], result[4]);
        CHECK_EQ(ctx, result[6], (31u << 27u) | 511u);
        CHECK_EQ(ctx, result[7], 1u);
    });
}

// Exercise the actual SM5 lookup at both boundaries of every interval,
// including non-power-of-two lists and a weight lost in float addition.
void TestRcLightCdf(test::TestContext& ctx)
{
    assets::ShaderAsset cs{};
    cs.debugName = "RcLightCdfCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = R"(#include "radiance_cascades.hlsl"
[numthreads(1, 1, 1)]
void main()
{
    [loop] for (uint e = 0u; e < 64u; ++e)
    {
        const uint at = RC_EMITTER_LIST + e * RC_EMITTER_WORDS;
        gWork[at + 1u] = asuint(e == 5u ? 1e-10f : 1.0f);
        gWork[at + 6u] = asuint(100.0f);
        gWork[at + 16u] = asuint(1.0f);
    }
    gWork[RcInfo(0u, 0u)] = 32u;
    gState[0] = RcBuildLightCdf(0u, 64u, float3(0,0,100), 0.5f) == 0.0f ? 1u : 0u;
    gState[1] = RcBuildLightCdf(1u, 64u, float3(0,0,0), 0.5f) == 0.0f ? 1u : 0u;
    [loop] for (uint count = 8u; count <= 64u; ++count)
    {
        const float scale = RcBuildLightCdf(0u, count, float3(0,0,0), 0.5f);
        gWork[RcLightWord(0u, 63u)] = asuint(scale);
        uint begin = 0u;
        bool ok = scale > 0.0f && RcLightScale(0u, count) == scale && RcLightScale(0u, 7u) == 0.0f;
        [loop] for (uint i = 0u; i < count; ++i)
        {
            const uint end = RcLightEnd(0u, i, count, scale);
            float a, b;
            const uint first = RcPickLight(0u, count, scale, float(begin) / RC_LIGHT_TICKS, a);
            const uint last = RcPickLight(0u, count, scale, float(end - 1u) / RC_LIGHT_TICKS, b);
            ok = ok && first == i && last == i && end > begin && a == b && a * RC_LIGHT_TICKS == float(end - begin);
            begin = end;
        }
        gState[count] = ok && begin == RC_LIGHT_TICKS ? 1u : 0u;
    }
}
)";
    RunGiUintPair(ctx, cs, 320u * 1024u, 1u, [&](const uint32_t* result, const uint32_t*)
    {
        CHECK_EQ(ctx, result[0], 1u);
        CHECK_EQ(ctx, result[1], 1u);
        for (uint32_t count = 8u; count <= 64u; ++count)
            CHECK_EQ(ctx, result[count], 1u);
    });
}

// Distinguish the two origins in the production MIS density. The first
// light is 2 m from the ray and 1 m from the aimed origin, the others
// 4 m and 3 m respectively. Keep the box term constant in both cases.
void TestRcShortListDensity(test::TestContext& ctx)
{
    assets::ShaderAsset cs{};
    cs.debugName = "RcShortListDensityCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = R"(#include "radiance_cascades.hlsl"
[numthreads(1, 1, 1)]
void main()
{
    [loop] for (uint i = 0u; i < 8u; ++i)
    {
        const uint at = RC_EMITTER_LIST + i * RC_EMITTER_WORDS;
        gWork[at + 1u] = asuint(1.0f);
        gWork[at + 6u] = asuint(i == 0u ? 2.0f : 4.0f);
        gWork[at + 7u] = gWork[at + 11u] = gWork[at + 15u] = asuint(0.5f);
        gWork[at + 16u] = asuint(6.0f);
    }
    const float3 o = float3(0,0,0);
    const float3 d = float3(0,0,1);
    // With fewer than eight emitters even a leftover table must be ignored.
    [loop] for (uint count = 1u; count <= 8u; ++count)
    {
        gWork[RC_EMITTER_COUNT] = count;
        gWork[RcLightWord(0u, 63u)] = asuint(count < 8u ? 1.0f : 0.0f);
        gState[count] = asuint(RcAimedDensity(0u, o, d, 0u, d, d));
    }
}
)";
    RunGiUintPair(ctx, cs, 320u * 1024u, 1u, [&](const uint32_t* result, const uint32_t*)
    {
        constexpr float boxPdf = (1.5f * 1.5f + 2.5f * 2.5f) / 6.f;
        for (uint32_t count = 1u; count <= 8u; ++count)
        {
            float density;
            std::memcpy(&density, &result[count], sizeof(density));
            const float ratio = count < 8u ? 4.f : 9.f;
            const float expected = boxPdf * ratio / (ratio + static_cast<float>(count - 1u));
            CHECK(ctx, std::abs(density - expected) < 1e-5f);
        }
    });
}

// The warp of the adaptive hemisphere: the rays per pair of directions are those the
// bytes ask for, the ratio is their density, and the weight survives the record.
void TestRcGuideUv(test::TestContext& ctx)
{
    assets::ShaderAsset cs{};
    cs.debugName = "RcGuideUvCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = R"(#include "radiance_cascades.hlsl"
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    // Byte of pair i: 1 + 3 * i, 191 at most. Even groups: all the same, no warp.
    const bool even = (id.x & 1u) == 0u;
    RcRayGuide g;
    g.total = 0u;
    [unroll] for (uint w = 0u; w < 16u; ++w)
    {
        const uint i = w * 4u;
        g.words[w] = even ? 0x07070707u : (1u + 3u * i) | ((4u + 3u * i) << 8u) | ((7u + 3u * i) << 16u) | ((10u + 3u * i) << 24u);
        g.total += RcByteSum(g.words[w]);
    }
    const float2 u0 = RcRayUv(id.x >> 1u, 3u);
    float ratio;
    const float2 u = RcGuideUv(g, u0, ratio);
    const uint pair = min((uint)(u.y * 8.0f), 7u) * 8u + min((uint)(u.x * 16.0f), 15u);
    const uint expected = even ? 448u : 6112u;
    bool good = g.total == expected && all(u >= 0.0f) && u.x < 0.5f && u.y < 1.0f && pair < 64u;
    if (even)
    {
        const float2 same = u0.x < 0.5f ? u0 : float2(u0.x - 0.5f, 1.0f - u0.y);
        good = good && all(abs(u - same) < 1e-4f) && abs(ratio - 1.0f) < 1e-6f;
    }
    else
    {
        good = good && abs(ratio - 64.0f * (float)(1u + 3u * pair) / 6112.0f) < 1e-4f;
        InterlockedAdd(gWork[min(pair, 63u)], 1u);
    }
    const uint2 packed = RcPackRayWeight(max(ratio, 0.4f)) | 0x400000u;
    good = good && abs(RcRayWeight(packed.x, packed.y) - 1.0f / max(ratio, 0.4f)) < 1e-4f && (packed.x & 0xFFFFFFu) == 0x400000u;
    gState[id.x] = good ? 1u : 0u;
}
)";
    constexpr uint32_t kRays = 32768u;   // half of them warped
    RunGiUintPair(ctx, cs, kRays, kRays / 64u, [&](const uint32_t* good, const uint32_t* counts)
    {
        uint32_t passed = 0u;
        for (uint32_t i = 0u; i < kRays; ++i)
            passed += good[i];
        CHECK_EQ(ctx, passed, kRays);
        for (uint32_t pair = 0u; pair < 64u; ++pair)
        {
            const float expected = 0.5f * kRays * static_cast<float>(1u + 3u * pair) / 6112.f;
            CHECK(ctx, std::abs(static_cast<float>(counts[pair]) - expected) < 4.f + 0.1f * expected);
        }
    });
}

void TestHashInsertCompareExchangeVulkan(test::TestContext& ctx)
{
    if (FindShaderTool(ShaderTool::Dxc).path.empty())
    {
        std::fprintf(stdout, "  # test_gi.cpp: dxc.exe not found, Vulkan compile skipped\n");
        return;
    }
    const assets::ShaderAsset cs = MakeHashInsertShader();
    assets::CompiledShaderArtifact compiled{};
    std::string error;
    const bool ok = ShaderCompiler::CompileForTarget(cs, assets::ShaderTargetProfile::Vulkan_SPIRV, compiled, &error);
    if (!ok)
        std::fprintf(stderr, "test_gi.cpp: Vulkan compile of GiHashInsertCS failed: %s\n", error.c_str());
    CHECK(ctx, ok);
    constexpr uint16_t kOpAtomicCompareExchange = 230u;
    constexpr uint16_t kOpAtomicIAdd = 234u;
    CHECK(ctx, SpirvHasOpcode(compiled.bytecode, kOpAtomicCompareExchange));
    CHECK(ctx, SpirvHasOpcode(compiled.bytecode, kOpAtomicIAdd));
}

// =============================================================================
// Package 1: BVH on the CPU
// =============================================================================
using collision::AABB;
using collision::BvhTriangle;
using collision::MeshBvh;
using collision::SceneBvh;
using collision::SceneBvhChangeKind;
using collision::SceneBvhInstanceDesc;
using collision::SceneBvhUpdateKind;
using collision::SceneRayHit;
using math::Mat4;
using math::Quat;
using math::Vec3;

struct TestMesh
{
    std::vector<float>    positions;
    std::vector<uint32_t> indices;
};

TestMesh MakeTriangle()
{
    return TestMesh{ { 0.f, 0.f, 0.f,  1.f, 0.f, 0.f,  0.f, 1.f, 0.f }, { 0u, 1u, 2u } };
}

TestMesh MakeCube(float h)
{
    TestMesh m;
    for (int i = 0; i < 8; ++i)
    {
        m.positions.push_back((i & 1) ? h : -h);
        m.positions.push_back((i & 2) ? h : -h);
        m.positions.push_back((i & 4) ? h : -h);
    }
    const uint32_t faces[6][4] = { {0,2,6,4}, {1,5,7,3}, {0,4,5,1}, {2,3,7,6}, {0,1,3,2}, {4,6,7,5} };
    for (const auto& f : faces)
    {
        m.indices.insert(m.indices.end(), { f[0], f[1], f[2], f[0], f[2], f[3] });
    }
    return m;
}

// n x n quads in XZ with a wavy height: many small triangles.
TestMesh MakeGrid(uint32_t n, float size)
{
    TestMesh m;
    for (uint32_t z = 0u; z <= n; ++z)
        for (uint32_t x = 0u; x <= n; ++x)
        {
            const float fx = (static_cast<float>(x) / n - 0.5f) * size;
            const float fz = (static_cast<float>(z) / n - 0.5f) * size;
            m.positions.insert(m.positions.end(), { fx, 0.3f * std::sin(fx * 3.f) * std::cos(fz * 2.f), fz });
        }
    for (uint32_t z = 0u; z < n; ++z)
        for (uint32_t x = 0u; x < n; ++x)
        {
            const uint32_t i = z * (n + 1u) + x;
            m.indices.insert(m.indices.end(), { i, i + 1u, i + n + 1u, i + 1u, i + n + 2u, i + n + 1u });
        }
    return m;
}

// UV sphere, fallback when the dragon cannot be loaded.
TestMesh MakeSphere(uint32_t rings, uint32_t segments, float r)
{
    TestMesh m;
    for (uint32_t y = 0u; y <= rings; ++y)
    {
        const float th = 3.14159265f * y / rings;
        for (uint32_t x = 0u; x <= segments; ++x)
        {
            const float ph = 6.2831853f * x / segments;
            m.positions.insert(m.positions.end(), { r * std::sin(th) * std::cos(ph), r * std::cos(th), r * std::sin(th) * std::sin(ph) });
        }
    }
    for (uint32_t y = 0u; y < rings; ++y)
        for (uint32_t x = 0u; x < segments; ++x)
        {
            const uint32_t i = y * (segments + 1u) + x;
            m.indices.insert(m.indices.end(), { i, i + segments + 1u, i + 1u, i + 1u, i + segments + 1u, i + segments + 2u });
        }
    return m;
}

// All submeshes of assets/Dragon/drache.glb merged into one mesh.
bool LoadDragon(TestMesh& out)
{
    const std::filesystem::path path = PathFromUtf8(KROM_SOURCE_DIR) / "assets" / "Dragon" / "drache.glb";
    if (!std::filesystem::exists(path))
        return false;
    engine::addons::gltf::GltfImporter importer;
    const assets::ImportedAssetBundle bundle = importer.Import(PathToUtf8(path));
    if (!bundle.Ok())
        return false;
    out = {};
    for (const assets::MeshAsset& mesh : bundle.meshes)
        for (const assets::SubMeshData& sub : mesh.submeshes)
        {
            const uint32_t base = static_cast<uint32_t>(out.positions.size() / 3u);
            out.positions.insert(out.positions.end(), sub.positions.begin(), sub.positions.end());
            for (const uint32_t i : sub.indices)
                out.indices.push_back(base + i);
        }
    return !out.indices.empty();
}

AABB MeshBounds(const TestMesh& m)
{
    AABB b{ Vec3{ 1e30f, 1e30f, 1e30f }, Vec3{ -1e30f, -1e30f, -1e30f } };
    for (size_t i = 0u; i + 2u < m.positions.size(); i += 3u)
    {
        b.min = Vec3{ std::min(b.min.x, m.positions[i]), std::min(b.min.y, m.positions[i + 1u]), std::min(b.min.z, m.positions[i + 2u]) };
        b.max = Vec3{ std::max(b.max.x, m.positions[i]), std::max(b.max.y, m.positions[i + 1u]), std::max(b.max.z, m.positions[i + 2u]) };
    }
    return b;
}

// Reference: every triangle, transformed to world, tested with the world ray.
struct BruteInstance
{
    const TestMesh* mesh = nullptr;
    Mat4 objectToWorld = Mat4::Identity();
};

float BruteForceClosest(const std::vector<BruteInstance>& instances, const Vec3& origin, const Vec3& dir,
                        float tMax, size_t* outInstance = nullptr)
{
    float best = -1.f;
    for (size_t k = 0u; k < instances.size(); ++k)
    {
        const TestMesh& m = *instances[k].mesh;
        const Mat4& w = instances[k].objectToWorld;
        for (size_t t = 0u; t + 2u < m.indices.size(); t += 3u)
        {
            BvhTriangle tri{};
            const uint32_t idx[3] = { m.indices[t], m.indices[t + 1u], m.indices[t + 2u] };
            float* dst[3] = { tri.v0, tri.v1, tri.v2 };
            for (int c = 0; c < 3; ++c)
            {
                const Vec3 p = w.TransformPoint(Vec3{ m.positions[idx[c] * 3u], m.positions[idx[c] * 3u + 1u], m.positions[idx[c] * 3u + 2u] });
                dst[c][0] = p.x; dst[c][1] = p.y; dst[c][2] = p.z;
            }
            float hitT = 0.f, u = 0.f, v = 0.f;
            if (collision::BvhRayTriangle(tri, origin, dir, 0.f, best >= 0.f ? best : tMax, hitT, u, v))
            {
                best = hitT;
                if (outInstance)
                    *outInstance = k;
            }
        }
    }
    return best;
}

// Rays from a sphere around the box towards random points inside it (mostly
// hits), every fourth one in a random direction (mostly misses).
struct TestRay { Vec3 origin; Vec3 dir; };

std::vector<TestRay> MakeRays(const AABB& box, size_t count, uint32_t seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> u01(0.f, 1.f);
    const Vec3 c = (box.min + box.max) * 0.5f;
    const float radius = std::max((box.max - box.min).Length(), 1e-3f);
    std::vector<TestRay> rays;
    rays.reserve(count);
    for (size_t i = 0u; i < count; ++i)
    {
        Vec3 onSphere{ u01(rng) * 2.f - 1.f, u01(rng) * 2.f - 1.f, u01(rng) * 2.f - 1.f };
        if (onSphere.LengthSq() < 1e-6f)
            onSphere = Vec3{ 1.f, 0.f, 0.f };
        const Vec3 origin = c + onSphere.Normalized() * radius;
        Vec3 target{ box.min.x + (box.max.x - box.min.x) * u01(rng),
                     box.min.y + (box.max.y - box.min.y) * u01(rng),
                     box.min.z + (box.max.z - box.min.z) * u01(rng) };
        Vec3 dir = (target - origin).Normalized();
        if (i % 4u == 3u)
            dir = Vec3{ u01(rng) * 2.f - 1.f, u01(rng) * 2.f - 1.f, u01(rng) * 2.f - 1.f }.Normalized();
        if (dir.LengthSq() < 0.5f)
            dir = Vec3{ 0.f, 0.f, 1.f };
        rays.push_back({ origin, dir });
    }
    return rays;
}

bool SameDistance(float a, float b)
{
    return std::fabs(a - b) <= 1e-4f * std::max(1.f, std::fabs(b));
}

// Compares a mesh BVH with brute force; returns the number of rays that disagree.
size_t CompareMeshWithBruteForce(const MeshBvh& bvh, const TestMesh& mesh, const std::vector<TestRay>& rays,
                                 size_t* outHits = nullptr)
{
    const std::vector<BruteInstance> brute{ { &mesh, Mat4::Identity() } };
    size_t mismatches = 0u, hits = 0u;
    for (const TestRay& ray : rays)
    {
        collision::BvhTriangleHit hit{};
        const bool bvhHit = bvh.IntersectClosest(ray.origin, ray.dir, 0.f, 1e30f, hit);
        const float ref = BruteForceClosest(brute, ray.origin, ray.dir, 1e30f);
        const bool refHit = ref >= 0.f;
        hits += refHit ? 1u : 0u;
        if (bvhHit != refHit || (bvhHit && !SameDistance(hit.t, ref)))
            ++mismatches;
        else if (bvhHit != bvh.IntersectAny(ray.origin, ray.dir, 0.f, 1e30f))
            ++mismatches;
    }
    if (outHits)
        *outHits = hits;
    return mismatches;
}

void TestBvhSingleTriangle(test::TestContext& ctx)
{
    const TestMesh m = MakeTriangle();
    MeshBvh bvh;
    CHECK(ctx, bvh.Build(m.positions, m.indices));
    CHECK_EQ(ctx, bvh.Nodes().size(), static_cast<size_t>(1u));
    CHECK_EQ(ctx, bvh.Triangles().size(), static_cast<size_t>(1u));

    collision::BvhTriangleHit hit{};
    CHECK(ctx, bvh.IntersectClosest(Vec3{ 0.25f, 0.25f, 2.f }, Vec3{ 0.f, 0.f, -1.f }, 0.f, 100.f, hit));
    CHECK(ctx, std::fabs(hit.t - 2.f) < 1e-5f);
    CHECK(ctx, std::fabs(hit.u - 0.25f) < 1e-5f && std::fabs(hit.v - 0.25f) < 1e-5f);
    // From behind (both faces count), outside, beyond tMax, parallel.
    CHECK(ctx, bvh.IntersectClosest(Vec3{ 0.25f, 0.25f, -1.f }, Vec3{ 0.f, 0.f, 1.f }, 0.f, 100.f, hit));
    CHECK(ctx, !bvh.IntersectClosest(Vec3{ 0.8f, 0.8f, 2.f }, Vec3{ 0.f, 0.f, -1.f }, 0.f, 100.f, hit));
    CHECK(ctx, !bvh.IntersectClosest(Vec3{ 0.25f, 0.25f, 2.f }, Vec3{ 0.f, 0.f, -1.f }, 0.f, 1.5f, hit));
    CHECK(ctx, !bvh.IntersectAny(Vec3{ -1.f, 0.25f, 0.f }, Vec3{ 1.f, 0.f, 0.f }, 0.f, 100.f));
}

void TestBvhCube(test::TestContext& ctx)
{
    const TestMesh m = MakeCube(1.f);
    MeshBvh bvh;
    CHECK(ctx, bvh.Build(m.positions, m.indices));
    const AABB b = bvh.Bounds();
    CHECK(ctx, b.min.x == -1.f && b.max.z == 1.f);
    const Vec3 dirs[6] = { {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1} };
    for (const Vec3& d : dirs)
    {
        collision::BvhTriangleHit hit{};
        const Vec3 origin = d * -5.f + Vec3{ 0.1f, 0.2f, 0.3f } * 0.5f;
        CHECK(ctx, bvh.IntersectClosest(origin, d, 0.f, 100.f, hit));
        const float expected = 4.f - Vec3::Dot(Vec3{ 0.05f, 0.1f, 0.15f }, d);   // near face at -1 along d
        CHECK(ctx, std::fabs(hit.t - expected) < 1e-4f);
        // From inside: hits the far face at distance 1 - offset.
        CHECK(ctx, bvh.IntersectClosest(Vec3{ 0.f, 0.f, 0.f }, d, 0.f, 100.f, hit));
        CHECK(ctx, std::fabs(hit.t - 1.f) < 1e-5f);
    }
    collision::BvhTriangleHit miss{};
    CHECK(ctx, !bvh.IntersectClosest(Vec3{ 3.f, 3.f, -5.f }, Vec3{ 0.f, 0.f, 1.f }, 0.f, 100.f, miss));
    const std::vector<TestRay> rays = MakeRays(b, 500u, 7u);
    CHECK_EQ(ctx, CompareMeshWithBruteForce(bvh, m, rays), static_cast<size_t>(0u));
}

void TestBvhGridVsBruteForce(test::TestContext& ctx)
{
    const TestMesh m = MakeGrid(48u, 10.f);
    MeshBvh bvh;
    CHECK(ctx, bvh.Build(m.positions, m.indices));
    CHECK_EQ(ctx, bvh.Triangles().size(), static_cast<size_t>(48u * 48u * 2u));
    for (const collision::BvhNode& n : bvh.Nodes())
        if (n.count > 0u)
            CHECK(ctx, n.count <= MeshBvh::kMaxLeafTriangles);
    size_t hits = 0u;
    const std::vector<TestRay> rays = MakeRays(bvh.Bounds(), 1000u, 11u);
    CHECK_EQ(ctx, CompareMeshWithBruteForce(bvh, m, rays, &hits), static_cast<size_t>(0u));
    CHECK(ctx, hits > 300u);
    // Triangle index of a hit names the source triangle.
    collision::BvhTriangleHit hit{};
    CHECK(ctx, bvh.IntersectClosest(Vec3{ -4.99f, 5.f, -4.99f }, Vec3{ 0.f, -1.f, 0.f }, 0.f, 100.f, hit));
    CHECK(ctx, bvh.Triangles()[hit.triangle].primitive < 2u);
}

// Builds a BLAS, checks it against brute force and prints build time and CPU rays per second.
void MeasureBlas(test::TestContext& ctx, const char* name, const TestMesh& m, size_t compareRays)
{
    MeshBvh bvh;
    CHECK(ctx, bvh.Build(m.positions, m.indices));
    const collision::MeshBvhBuildStats& stats = bvh.BuildStats();
    std::fprintf(stdout, "  # test_gi.cpp: BLAS %s: %u triangles (%u degenerate dropped), %u nodes, %u leaves, depth %u, build %.2f ms\n",
                 name, stats.inputTriangles - stats.degenerateTriangles,
                 stats.degenerateTriangles, stats.nodes, stats.leaves, stats.maxDepth, stats.buildMs);

    const std::vector<TestRay> rays = MakeRays(bvh.Bounds(), compareRays, 23u);
    size_t hits = 0u;
    CHECK_EQ(ctx, CompareMeshWithBruteForce(bvh, m, rays, &hits), static_cast<size_t>(0u));
    CHECK(ctx, hits * 10u > compareRays);

    // CPU rays per second on one core (closest and any hit).
    const std::vector<TestRay> perfRays = MakeRays(bvh.Bounds(), 100000u, 29u);
    collision::BvhTraversalStats traversal{};
    auto start = std::chrono::steady_clock::now();
    size_t closestHits = 0u;
    for (const TestRay& ray : perfRays)
    {
        collision::BvhTriangleHit hit{};
        closestHits += bvh.IntersectClosest(ray.origin, ray.dir, 0.f, 1e30f, hit, &traversal) ? 1u : 0u;
    }
    const double closestS = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    start = std::chrono::steady_clock::now();
    size_t anyHits = 0u;
    for (const TestRay& ray : perfRays)
        anyHits += bvh.IntersectAny(ray.origin, ray.dir, 0.f, 1e30f) ? 1u : 0u;
    const double anyS = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    CHECK_EQ(ctx, closestHits, anyHits);
    CHECK_EQ(ctx, traversal.stackOverflows, 0u);
    std::fprintf(stdout, "  # test_gi.cpp: CPU rays/s (1 core): closest %.0f, any %.0f; %.1f nodes and %.1f triangle tests per closest ray, max stack %u\n",
                 perfRays.size() / closestS, perfRays.size() / anyS,
                 static_cast<double>(traversal.nodesVisited) / perfRays.size(),
                 static_cast<double>(traversal.triangleTests) / perfRays.size(), traversal.maxStackDepth);
}

void TestBvhDragonVsBruteForce(test::TestContext& ctx)
{
    TestMesh dragon;
    if (LoadDragon(dragon))
        MeasureBlas(ctx, "dragon (assets/Dragon/drache.glb)", dragon, 2000u);
    else
        std::fprintf(stdout, "  # test_gi.cpp: assets/Dragon/drache.glb not loadable, procedural mesh only\n");
    // The dragon is low-poly; a dense mesh gives meaningful build and ray numbers.
    MeasureBlas(ctx, "sphere 120x240", MakeSphere(120u, 240u, 1.f), 300u);
}

void TestBvhDegenerateAndEmpty(test::TestContext& ctx)
{
    MeshBvh empty;
    CHECK(ctx, !empty.Build(std::vector<float>{}, std::vector<uint32_t>{}));
    CHECK(ctx, empty.Empty());
    collision::BvhTriangleHit hit{};
    CHECK(ctx, !empty.IntersectClosest(Vec3{}, Vec3{ 0.f, 0.f, 1.f }, 0.f, 10.f, hit));
    CHECK(ctx, !empty.IntersectAny(Vec3{}, Vec3{ 0.f, 0.f, 1.f }, 0.f, 10.f));

    // Zero-area, repeated vertex, NaN, out-of-range index; one good triangle.
    const float nan = std::nanf("");
    const std::vector<float> positions = { 0,0,0, 1,0,0, 2,0,0, 0,1,0, nan,0,0 };
    const std::vector<uint32_t> indices = { 0,1,2,  0,0,1,  0,1,4,  0,1,9,  0,1,3,  7 };
    MeshBvh bvh;
    CHECK(ctx, bvh.Build(positions, indices));
    CHECK_EQ(ctx, bvh.BuildStats().inputTriangles, 5u);
    CHECK_EQ(ctx, bvh.BuildStats().degenerateTriangles, 4u);
    CHECK_EQ(ctx, bvh.Triangles().size(), static_cast<size_t>(1u));
    CHECK_EQ(ctx, bvh.Triangles()[0].primitive, 4u);
    CHECK(ctx, bvh.IntersectClosest(Vec3{ 0.2f, 0.2f, 1.f }, Vec3{ 0.f, 0.f, -1.f }, 0.f, 10.f, hit));

    // Only degenerate triangles: empty, no crash.
    MeshBvh allBad;
    CHECK(ctx, !allBad.Build(std::vector<float>{ 0,0,0, 1,1,1, 2,2,2 }, std::vector<uint32_t>{ 0,1,2 }));
    CHECK(ctx, allBad.Empty());

    // Many identical triangles (equal centroids): splits must still terminate.
    std::vector<uint32_t> same;
    for (int i = 0; i < 100; ++i)
        same.insert(same.end(), { 0u, 1u, 3u });
    MeshBvh stacked;
    CHECK(ctx, stacked.Build(positions, same));
    for (const collision::BvhNode& n : stacked.Nodes())
        if (n.count > 0u)
            CHECK(ctx, n.count <= MeshBvh::kMaxLeafTriangles);
    CHECK(ctx, stacked.IntersectAny(Vec3{ 0.2f, 0.2f, 1.f }, Vec3{ 0.f, 0.f, -1.f }, 0.f, 10.f));
}

std::shared_ptr<const MeshBvh> BuildShared(const TestMesh& m)
{
    auto bvh = std::make_shared<MeshBvh>();
    bvh->Build(m.positions, m.indices);
    return bvh;
}

SceneBvhInstanceDesc MakeInstance(uint64_t key, std::shared_ptr<const MeshBvh> blas, const Mat4& m, uint64_t version = 1u)
{
    SceneBvhInstanceDesc d{};
    d.key = key;
    d.entity = static_cast<uint32_t>(key);
    d.submesh = 0u;
    d.materialId = static_cast<uint32_t>(key) * 10u;
    d.blas = std::move(blas);
    d.objectToWorld = m;
    d.transformVersion = version;
    return d;
}

// Scene BVH against brute force; returns rays that disagree (distance or instance).
size_t CompareSceneWithBruteForce(const SceneBvh& scene, const std::vector<BruteInstance>& brute,
                                  const std::vector<uint64_t>& keys, const std::vector<TestRay>& rays,
                                  size_t* outHits = nullptr)
{
    size_t mismatches = 0u, hits = 0u;
    for (const TestRay& ray : rays)
    {
        SceneRayHit hit{};
        const bool bvhHit = scene.TraceClosest(ray.origin, ray.dir, 0.f, 1e30f, hit);
        size_t refInstance = 0u;
        const float ref = BruteForceClosest(brute, ray.origin, ray.dir, 1e30f, &refInstance);
        const bool refHit = ref >= 0.f;
        hits += refHit ? 1u : 0u;
        if (bvhHit != refHit)
            ++mismatches;
        else if (bvhHit && (!SameDistance(hit.distance, ref) ||
                            (hit.key != keys[refInstance] && std::fabs(hit.distance - ref) > 1e-5f)))
            ++mismatches;
        else if (bvhHit != scene.TraceAny(ray.origin, ray.dir, 0.f, 1e30f))
            ++mismatches;
    }
    if (outHits)
        *outHits = hits;
    return mismatches;
}

AABB SceneBounds(const SceneBvh& scene)
{
    AABB b{ Vec3{ 1e30f, 1e30f, 1e30f }, Vec3{ -1e30f, -1e30f, -1e30f } };
    for (uint32_t i = 0u; i < scene.InstanceCount(); ++i)
    {
        const AABB ib = scene.InstanceBounds(i);
        b.min = Vec3{ std::min(b.min.x, ib.min.x), std::min(b.min.y, ib.min.y), std::min(b.min.z, ib.min.z) };
        b.max = Vec3{ std::max(b.max.x, ib.max.x), std::max(b.max.y, ib.max.y), std::max(b.max.z, ib.max.z) };
    }
    return b;
}

void TestSceneBvhInstancesVsBruteForce(test::TestContext& ctx)
{
    const TestMesh grid = MakeGrid(16u, 2.f);
    const TestMesh cube = MakeCube(0.5f);
    const auto gridBlas = BuildShared(grid);
    const auto cubeBlas = BuildShared(cube);
    const Mat4 transforms[5] = {
        Mat4::Identity(),
        Mat4::Translation(Vec3{ 3.f, 0.5f, -1.f }),
        Mat4::TRS(Vec3{ -2.f, 1.f, 2.f }, Quat::FromEulerDeg(30.f, 45.f, 10.f), Vec3{ 1.f, 1.f, 1.f }),
        Mat4::TRS(Vec3{ 0.f, 2.f, 0.f }, Quat::FromEulerDeg(0.f, 20.f, 70.f), Vec3{ 2.f, 0.5f, 1.5f }),
        Mat4::TRS(Vec3{ 1.f, -1.f, 3.f }, Quat::FromEulerDeg(10.f, 0.f, 0.f), Vec3{ -1.f, 1.f, 0.7f }),  // mirrored
    };
    std::vector<SceneBvhInstanceDesc> descs;
    std::vector<BruteInstance> brute;
    std::vector<uint64_t> keys;
    for (uint64_t k = 0u; k < 5u; ++k)
    {
        const bool useGrid = (k % 2u) == 0u;
        descs.push_back(MakeInstance(k + 1u, useGrid ? gridBlas : cubeBlas, transforms[k]));
        brute.push_back({ useGrid ? &grid : &cube, transforms[k] });
        keys.push_back(k + 1u);
    }
    SceneBvh scene;
    scene.Update(descs);
    CHECK_EQ(ctx, scene.InstanceCount(), 5u);
    CHECK(ctx, scene.LastUpdate().kind == SceneBvhUpdateKind::Rebuild);
    // Two BLAS shared by five instances: packed once each.
    CHECK_EQ(ctx, scene.BlasNodes().size(), gridBlas->Nodes().size() + cubeBlas->Nodes().size());
    CHECK_EQ(ctx, scene.InstancedTriangleCount(), static_cast<uint64_t>(3u * grid.indices.size() / 3u + 2u * 12u));

    size_t hits = 0u;
    const std::vector<TestRay> rays = MakeRays(SceneBounds(scene), 2000u, 31u);
    const size_t mismatches = CompareSceneWithBruteForce(scene, brute, keys, rays, &hits);
    CHECK(ctx, mismatches * 1000u <= rays.size());   // at most 0.1 % (grazing edges)
    CHECK(ctx, hits > 300u);
    if (mismatches)
        std::fprintf(stdout, "  # test_gi.cpp: %zu of %zu instanced rays differ from brute force\n", mismatches, rays.size());

    // Hit details: straight down onto the translated cube's top face.
    SceneRayHit hit{};
    CHECK(ctx, scene.TraceClosest(Vec3{ 3.1f, 5.f, -0.9f }, Vec3{ 0.f, -1.f, 0.f }, 0.f, 100.f, hit));
    CHECK_EQ(ctx, hit.key, 2ull);
    CHECK_EQ(ctx, hit.entity, 2u);
    CHECK(ctx, std::fabs(hit.distance - 4.f) < 1e-4f);   // top face at y = 1
    CHECK(ctx, std::fabs(std::fabs(hit.normal.y) - 1.f) < 1e-4f);
    CHECK(ctx, std::fabs(hit.position.y - 1.f) < 1e-4f);
    CHECK_EQ(ctx, scene.Instances()[hit.instance].materialId, 20u);
}

void TestSceneBvhMoveRefitAndRebuild(test::TestContext& ctx)
{
    const TestMesh cube = MakeCube(0.4f);
    const auto blas = BuildShared(cube);
    // 20 x 20 cubes on a grid.
    std::vector<SceneBvhInstanceDesc> descs;
    std::vector<BruteInstance> brute;
    std::vector<uint64_t> keys;
    for (uint32_t i = 0u; i < 400u; ++i)
    {
        const Mat4 m = Mat4::Translation(Vec3{ static_cast<float>(i % 20u) * 2.f, 0.f, static_cast<float>(i / 20u) * 2.f });
        descs.push_back(MakeInstance(i + 1u, blas, m));
        brute.push_back({ &cube, m });
        keys.push_back(i + 1u);
    }
    SceneBvh scene;
    scene.Update(descs);
    const uint64_t v0 = scene.Version();

    // Move one cube up by 10: refit, and the hit moves with it.
    descs[5].objectToWorld = Mat4::Translation(Vec3{ 10.f, 10.f, 0.f });
    descs[5].transformVersion = 2u;
    brute[5].objectToWorld = descs[5].objectToWorld;
    scene.Update(descs);
    CHECK(ctx, scene.LastUpdate().kind == SceneBvhUpdateKind::Refit);
    CHECK(ctx, scene.Version() > v0);
    SceneRayHit hit{};
    CHECK(ctx, scene.TraceClosest(Vec3{ 10.f, 20.f, 0.f }, Vec3{ 0.f, -1.f, 0.f }, 0.f, 100.f, hit));
    CHECK_EQ(ctx, hit.key, 6ull);
    CHECK(ctx, std::fabs(hit.distance - 9.6f) < 1e-4f);
    const std::vector<TestRay> rays = MakeRays(SceneBounds(scene), 1500u, 41u);
    CHECK(ctx, CompareSceneWithBruteForce(scene, brute, keys, rays) * 1000u <= rays.size());

    // A version change without a new matrix is not a move.
    descs[7].transformVersion = 5u;
    const uint64_t v1 = scene.Version();
    scene.Update(descs);
    CHECK(ctx, scene.LastUpdate().kind == SceneBvhUpdateKind::None);
    CHECK_EQ(ctx, scene.Version(), v1);

    // Move a quarter of them: rebuild, same answers as brute force.
    for (uint32_t i = 0u; i < 400u; i += 4u)
    {
        descs[i].objectToWorld = Mat4::Translation(Vec3{ static_cast<float>(i % 20u) * 2.f, 3.f, static_cast<float>(i / 20u) * 2.f + 1.f });
        descs[i].transformVersion = 9u;
        brute[i].objectToWorld = descs[i].objectToWorld;
    }
    scene.Update(descs);
    CHECK(ctx, scene.LastUpdate().kind == SceneBvhUpdateKind::Rebuild);
    CHECK_EQ(ctx, scene.LastUpdate().moved, 100u);
    const std::vector<TestRay> rays2 = MakeRays(SceneBounds(scene), 1500u, 43u);
    CHECK(ctx, CompareSceneWithBruteForce(scene, brute, keys, rays2) * 1000u <= rays2.size());

    // Refit after the rebuild gives the same answers as a fresh rebuild.
    descs[1].objectToWorld = Mat4::Translation(Vec3{ 2.5f, 1.f, 0.5f });
    descs[1].transformVersion = 10u;
    brute[1].objectToWorld = descs[1].objectToWorld;
    scene.Update(descs);
    CHECK(ctx, scene.LastUpdate().kind == SceneBvhUpdateKind::Refit);
    SceneBvh fresh;
    fresh.Update(descs);
    const std::vector<TestRay> rays3 = MakeRays(SceneBounds(fresh), 1500u, 47u);
    size_t differ = 0u;
    for (const TestRay& ray : rays3)
    {
        SceneRayHit a{}, b{};
        const bool ha = scene.TraceClosest(ray.origin, ray.dir, 0.f, 1e30f, a);
        const bool hb = fresh.TraceClosest(ray.origin, ray.dir, 0.f, 1e30f, b);
        if (ha != hb || (ha && (a.key != b.key || a.distance != b.distance)))
            ++differ;
    }
    CHECK_EQ(ctx, differ, static_cast<size_t>(0u));
    CHECK(ctx, CompareSceneWithBruteForce(scene, brute, keys, rays3) * 1000u <= rays3.size());
}

void TestSceneBvhLocalMotion(test::TestContext& ctx)
{
    const TestMesh cube = MakeCube(0.5f);
    const auto blas = BuildShared(cube);
    std::vector<SceneBvhInstanceDesc> descs;
    std::vector<BruteInstance> brute;
    std::vector<uint64_t> keys;
    for (uint32_t i = 0u; i < 64u; ++i)
    {
        const auto m = Mat4::Translation({ 2.f * (i % 8u), 0.f, 2.f * (i / 8u) });
        descs.push_back(MakeInstance(i + 1u, blas, m));
        brute.push_back({ &cube, m });
        keys.push_back(i + 1u);
    }
    SceneBvh scene;
    scene.Update(descs);
    for (uint32_t i = 0u; i < descs.size(); ++i)
    {
        descs[i].objectToWorld = Mat4::TRS({ 2.f * (i % 8u) + 0.05f, 0.f, 2.f * (i / 8u) },
                                          Quat::FromEulerDeg(0.f, 4.f, 0.f), { 1.f, 1.f, 1.f });
        ++descs[i].transformVersion;
        brute[i].objectToWorld = descs[i].objectToWorld;
    }
    scene.Update(descs);
    CHECK(ctx, scene.LastUpdate().kind == SceneBvhUpdateKind::Refit);
    CHECK_EQ(ctx, scene.LastUpdate().moved, 64u);
    CHECK_EQ(ctx, scene.Changes().size(), descs.size());
    const auto rays = MakeRays(SceneBounds(scene), 1500u, 926u);
    CHECK(ctx, CompareSceneWithBruteForce(scene, brute, keys, rays) * 1000u <= rays.size());
}

void TestParallelWideBvh(test::TestContext& ctx)
{
    const auto cube = BuildShared(MakeCube(0.5f));
    std::vector<SceneBvhInstanceDesc> descs;
    for (uint32_t i = 0u; i < 1024u; ++i)
        descs.push_back(MakeInstance(i + 1u, cube, Mat4::Translation({float(i % 32u), 0.f, float(i / 32u)})));
    jobs::JobSystem pool;
    pool.Initialize(2u);
    SceneBvh reference, candidate;
    const auto equal = [](const auto& a, const auto& b)
    {
        return a.size() == b.size() && !a.empty() &&
               std::memcmp(a.data(), b.data(), a.size() * sizeof(a[0])) == 0;
    };
    for (auto policy : { SceneBvh::WideUpdate::Rebuild, SceneBvh::WideUpdate::AllowRefit })
    {
        reference.Update(descs);
        candidate.Update(descs);
        CHECK(ctx, renderer::addons::scene_bvh::PrepareWideBvh(candidate, policy, pool));
        CHECK(ctx, equal(reference.WideTlasNodes(policy), candidate.WideTlasNodes(policy)));
        CHECK(ctx, equal(reference.WideBlasNodes(), candidate.WideBlasNodes()));
        CHECK(ctx, equal(reference.WideInstances(), candidate.WideInstances()));
        descs[17].objectToWorld = Mat4::Translation({17.f, 0.1f, 0.f});
        ++descs[17].transformVersion;
    }
    pool.Shutdown();
}

void TestSceneBvhUnchangedScene(test::TestContext& ctx)
{
    const auto blas = BuildShared(MakeCube(0.5f));
    std::vector<SceneBvhInstanceDesc> descs;
    for (uint32_t i = 0u; i < 10u; ++i)
        descs.push_back(MakeInstance(i + 1u, blas, Mat4::Translation(Vec3{ static_cast<float>(i) * 2.f, 0.f, 0.f })));
    SceneBvh scene;
    scene.Update(descs);
    CHECK_EQ(ctx, scene.Changes().size(), static_cast<size_t>(10u));
    // Until kRestingFrames the instances are "moving"; then all become resting once.
    for (uint32_t frame = 1u; frame < SceneBvh::kRestingFrames; ++frame)
    {
        const uint64_t before = scene.Version();
        scene.Update(descs);
        CHECK(ctx, scene.Changes().empty());
        CHECK_EQ(ctx, scene.Version(), before);
        CHECK_EQ(ctx, scene.Instances()[0].flags & collision::kSceneBvhInstanceResting, 0u);
    }
    scene.Update(descs);
    CHECK_EQ(ctx, scene.LastUpdate().restingChanged, 10u);
    CHECK_EQ(ctx, scene.GeometryVersion(), 1ull);   // the resting bit is no geometry change
    CHECK(ctx, scene.LastUpdate().kind == SceneBvhUpdateKind::None);
    CHECK_EQ(ctx, scene.Instances()[0].flags & collision::kSceneBvhInstanceResting, collision::kSceneBvhInstanceResting);
    const uint64_t settled = scene.Version();
    const uint64_t blasVersion = scene.BlasPoolVersion();
    for (int frame = 0; frame < 50; ++frame)
    {
        scene.Update(descs);
        CHECK(ctx, scene.Changes().empty());
    }
    CHECK_EQ(ctx, scene.Version(), settled);
    CHECK_EQ(ctx, scene.BlasPoolVersion(), blasVersion);
    CHECK(ctx, scene.LastUpdate().kind == SceneBvhUpdateKind::None);

    // A resting instance that moves loses the bit.
    descs[3].objectToWorld = Mat4::Translation(Vec3{ 6.f, 1.f, 0.f });
    descs[3].transformVersion = 2u;
    scene.Update(descs);
    CHECK_EQ(ctx, scene.Instances()[scene.FindInstance(4u)].flags & collision::kSceneBvhInstanceResting, 0u);
    CHECK_EQ(ctx, scene.Instances()[scene.FindInstance(5u)].flags & collision::kSceneBvhInstanceResting,
             collision::kSceneBvhInstanceResting);
}

void TestSceneBvhStationaryTlas(test::TestContext& ctx)
{
    const auto blas = BuildShared(MakeCube(0.5f));
    std::vector<SceneBvhInstanceDesc> descs;
    for (uint32_t i = 0u; i < 3u; ++i)
        descs.push_back(MakeInstance(i + 1u, blas, Mat4::Translation({ 2.f * i, 0.f, 0.f })));
    SceneBvh scene;
    scene.Update(descs);
    const auto leaves = [](const auto& nodes) {
        uint32_t mask = 0u;
        for (const auto& node : nodes)
            for (unsigned i = 0; i < 4; ++i)
                if (node.count[i] && node.child[i] < 32u)
                    mask |= 1u << node.child[i];
        return mask;
    };
    CHECK_EQ(ctx, leaves(scene.BuildStationaryTlas()), 7u);
    const auto move = [&](uint32_t i, float y) {
        descs[i].objectToWorld = Mat4::Translation({ 2.f * i, y, 0.f });
        ++descs[i].transformVersion;
    };
    move(1u, 1.f);
    scene.Update(descs);
    CHECK_EQ(ctx, leaves(scene.BuildStationaryTlas()), 5u);
    CHECK_EQ(ctx, leaves(scene.WideTlasNodes()), 7u);
    const auto version = scene.StationaryVersion();
    move(1u, 2.f);
    scene.Update(descs);
    CHECK_EQ(ctx, scene.StationaryVersion(), version);
    for (uint32_t i = 1u; i < SceneBvh::kRestingFrames; ++i)
        scene.Update(descs);
    CHECK_EQ(ctx, scene.MovingCount(), 1u);
    scene.Update(descs);
    CHECK(ctx, scene.StationaryVersion() != version);
    CHECK_EQ(ctx, leaves(scene.BuildStationaryTlas()), 7u);
    move(0u, 3.f);
    move(1u, 3.f);
    move(2u, 3.f);
    scene.Update(descs);
    CHECK(ctx, scene.BuildStationaryTlas().empty());
    CHECK_EQ(ctx, leaves(scene.WideTlasNodes()), 7u);
    descs.erase(descs.begin());
    descs.push_back(MakeInstance(4u, blas, Mat4::Identity()));
    scene.Update(descs);
    CHECK_EQ(ctx, leaves(scene.BuildStationaryTlas()), 4u);
    scene.Clear();
    CHECK_EQ(ctx, scene.MovingCount(), 0u);
    CHECK(ctx, scene.BuildStationaryTlas().empty());
}

void TestSceneBvhChangeList(test::TestContext& ctx)
{
    const auto blas = BuildShared(MakeCube(0.5f));
    std::vector<SceneBvhInstanceDesc> descs;
    for (uint32_t i = 0u; i < 4u; ++i)
        descs.push_back(MakeInstance(i + 1u, blas, Mat4::Translation(Vec3{ static_cast<float>(i) * 3.f, 0.f, 0.f })));
    SceneBvh scene;
    scene.Update(descs);
    CHECK_EQ(ctx, scene.Changes().size(), static_cast<size_t>(4u));
    for (const auto& c : scene.Changes())
        CHECK(ctx, c.kind == SceneBvhChangeKind::Added && c.oldBounds.min.x > c.oldBounds.max.x);

    // Move instance 2, remove 3, add 9.
    descs[1].objectToWorld = Mat4::Translation(Vec3{ 3.f, 4.f, 0.f });
    descs[1].transformVersion = 2u;
    descs.erase(descs.begin() + 2);
    descs.push_back(MakeInstance(9u, blas, Mat4::Translation(Vec3{ 0.f, 0.f, 8.f })));
    scene.Update(descs);
    CHECK(ctx, scene.LastUpdate().kind == SceneBvhUpdateKind::Rebuild);
    CHECK_EQ(ctx, scene.Changes().size(), static_cast<size_t>(3u));
    bool moved = false, removed = false, added = false;
    for (const auto& c : scene.Changes())
    {
        if (c.kind == SceneBvhChangeKind::Moved)
        {
            moved = c.key == 2u && std::fabs(c.oldBounds.min.y + 0.5f) < 1e-5f && std::fabs(c.newBounds.min.y - 3.5f) < 1e-5f &&
                    std::fabs(c.newBounds.min.x - 2.5f) < 1e-5f;
        }
        if (c.kind == SceneBvhChangeKind::Removed)
            removed = c.key == 3u && std::fabs(c.oldBounds.min.x - 5.5f) < 1e-5f && c.newBounds.min.x > c.newBounds.max.x;
        if (c.kind == SceneBvhChangeKind::Added)
            added = c.key == 9u && std::fabs(c.newBounds.max.z - 8.5f) < 1e-5f;
    }
    CHECK(ctx, moved);
    CHECK(ctx, removed);
    CHECK(ctx, added);
    CHECK_EQ(ctx, scene.InstanceCount(), 4u);
    CHECK_EQ(ctx, scene.FindInstance(3u), UINT32_MAX);
    SceneRayHit hit{};
    CHECK(ctx, !scene.TraceClosest(Vec3{ 6.f, 5.f, 0.f }, Vec3{ 0.f, -1.f, 0.f }, 0.f, 100.f, hit));
    CHECK(ctx, scene.TraceClosest(Vec3{ 0.f, 5.f, 8.f }, Vec3{ 0.f, -1.f, 0.f }, 0.f, 100.f, hit));
    CHECK_EQ(ctx, hit.key, 9ull);

    // Next frame without changes: empty list.
    scene.Update(descs);
    CHECK(ctx, scene.Changes().empty());

    // Swapping the BLAS of an instance counts as a change at that place.
    descs[0].blas = BuildShared(MakeCube(1.f));
    scene.Update(descs);
    CHECK_EQ(ctx, scene.Changes().size(), static_cast<size_t>(1u));
    CHECK(ctx, scene.Changes()[0].kind == SceneBvhChangeKind::Moved && scene.Changes()[0].key == 1u);
    CHECK(ctx, std::fabs(scene.Changes()[0].newBounds.max.x - 1.f) < 1e-5f);
}

void TestSceneBvhEmpty(test::TestContext& ctx)
{
    SceneBvh scene;
    scene.Update({});
    SceneRayHit hit{};
    CHECK(ctx, !scene.TraceClosest(Vec3{}, Vec3{ 0.f, 0.f, 1.f }, 0.f, 100.f, hit));
    CHECK(ctx, !scene.TraceAny(Vec3{}, Vec3{ 0.f, 0.f, 1.f }, 0.f, 100.f));
    CHECK_EQ(ctx, scene.Version(), 0ull);
    CHECK(ctx, scene.TlasNodes().empty());

    // Instances without a usable BLAS are left out.
    std::vector<SceneBvhInstanceDesc> descs;
    descs.push_back(MakeInstance(1u, std::make_shared<MeshBvh>(), Mat4::Identity()));
    descs.push_back(MakeInstance(2u, nullptr, Mat4::Identity()));
    scene.Update(descs);
    CHECK_EQ(ctx, scene.InstanceCount(), 0u);
    CHECK(ctx, !scene.TraceAny(Vec3{}, Vec3{ 0.f, 0.f, 1.f }, 0.f, 100.f));

    // One instance, then none: back to empty.
    descs.push_back(MakeInstance(3u, BuildShared(MakeCube(1.f)), Mat4::Identity()));
    scene.Update(descs);
    CHECK_EQ(ctx, scene.InstanceCount(), 1u);
    CHECK(ctx, scene.TraceAny(Vec3{ 0.f, 0.f, -5.f }, Vec3{ 0.f, 0.f, 1.f }, 0.f, 100.f));
    scene.Update({});
    CHECK_EQ(ctx, scene.InstanceCount(), 0u);
    CHECK(ctx, scene.TlasNodes().empty());
    CHECK(ctx, !scene.TraceAny(Vec3{ 0.f, 0.f, -5.f }, Vec3{ 0.f, 0.f, 1.f }, 0.f, 100.f));
    // The unused BLAS data was compacted away.
    CHECK(ctx, scene.BlasNodes().empty());
}

// The 4-wide form (collision/WideBvh.hpp) the GPU traverses: same hits as the
// binary SceneBvh, every binary leaf exactly once, fewer node visits, and the
// lazy arrays follow moves and an emptied scene.
void CheckWideTreeCoversLeaves(test::TestContext& ctx, const std::vector<collision::BvhNode>& binary,
                               const std::vector<collision::Bvh4Node>& wide, uint32_t root)
{
    uint64_t binaryLeafItems = 0u, wideLeafItems = 0u;
    for (const collision::BvhNode& n : binary)
        binaryLeafItems += n.count;
    std::vector<uint32_t> todo{ root };
    size_t visited = 0u;
    bool inRange = true;
    while (!todo.empty())
    {
        const uint32_t index = todo.back();
        todo.pop_back();
        if (index >= wide.size()) { inRange = false; break; }
        ++visited;
        const collision::Bvh4Node& n = wide[index];
        for (uint32_t i = 0u; i < 4u; ++i)
        {
            if (n.child[i] == collision::kBvh4EmptyChild)
                continue;
            if (n.count[i] > 0u)
                wideLeafItems += n.count[i];
            else
                todo.push_back(root + n.child[i]);
        }
    }
    CHECK(ctx, inRange);
    CHECK_EQ(ctx, wideLeafItems, binaryLeafItems);
    CHECK(ctx, visited <= binary.size() / 2u + 1u);
}

// WideBvhTraceReaches (the ray at a lamp of the radiance cascades) answers exactly
// what the closest hit does: "is it this instance", for less work.
void TestWideBvhReaches(test::TestContext& ctx)
{
    const auto gridBlas = BuildShared(MakeGrid(24u, 6.f));
    const auto cubeBlas = BuildShared(MakeCube(0.5f));
    const auto sphereBlas = BuildShared(MakeSphere(12u, 24u, 0.7f));
    const auto triangleBlas = BuildShared(MakeTriangle());
    std::vector<SceneBvhInstanceDesc> descs;
    // Floor and ceiling: flat boxes, one of them carrying lamps that touch it.
    descs.push_back(MakeInstance(1u, gridBlas, Mat4::Identity()));
    descs.push_back(MakeInstance(2u, gridBlas, Mat4::Translation(Vec3{ 0.f, 5.f, 0.f })));
    for (uint32_t i = 0u; i < 80u; ++i)
    {
        const float f = static_cast<float>(i);
        const auto& blas = (i % 4u == 0u) ? cubeBlas : (i % 4u == 1u) ? sphereBlas : (i % 4u == 2u) ? triangleBlas : gridBlas;
        const float size = (i % 4u == 3u) ? 0.08f : 1.f;
        const Vec3 scale = (i % 7u == 0u) ? Vec3{ -size, 0.3f * size, 1.3f * size } : Vec3{ size, size, 0.6f * size };
        Mat4 world = Mat4::TRS(Vec3{ static_cast<float>(i % 10u) * 1.1f - 5.f, 0.1f + 0.7f * static_cast<float>(i % 7u),
                                     static_cast<float>(i / 10u) * 1.1f - 4.f },
                               Quat::FromEulerDeg(13.f * f, 29.f * f, 7.f * f), scale);
        // A sheared one now and then (parent scaled, child turned).
        if (i % 5u == 0u)
            world = Mat4::TRS(Vec3{}, Quat::Identity(), Vec3{ 1.f, 0.5f, 1.2f }) * world;
        descs.push_back(MakeInstance(10u + i, blas, world));
    }
    SceneBvh scene;
    scene.Update(descs);
    const auto& tlas = scene.WideTlasNodes();
    const auto& blas = scene.WideBlasNodes();
    const auto& instances = scene.WideInstances();
    const uint32_t tlasCount = static_cast<uint32_t>(tlas.size());

    const std::vector<TestRay> rays = MakeRays(SceneBounds(scene), 40000u, 91u);
    size_t mismatches = 0u, reached = 0u, blocked = 0u;
    collision::BvhTraversalStats full{}, reach{};
    for (size_t i = 0u; i < rays.size(); ++i)
    {
        const uint32_t target = static_cast<uint32_t>(i % instances.size());
        Vec3 dir = rays[i].dir;
        if (i % 4u != 0u)   // aimed into the target, as RC_TRACE does; the rest go anywhere
        {
            const collision::AABB box = collision::WideBvhNodeBounds(blas[instances[target].blasNodeOffset]);
            const Vec3 c = (box.min + box.max) * 0.5f + (box.max - box.min) * (0.3f * rays[i].dir.x);
            const auto& m = instances[target].worldToObject;
            // Solve worldToObject * p = c for the world point (Cramer).
            const Vec3 r0{ m[0], m[1], m[2] }, r1{ m[4], m[5], m[6] }, r2{ m[8], m[9], m[10] };
            const Vec3 b{ c.x - m[3], c.y - m[7], c.z - m[11] };
            const Vec3 c12 = Vec3::Cross(r1, r2), c20 = Vec3::Cross(r2, r0), c01 = Vec3::Cross(r0, r1);
            const Vec3 p = (c12 * b.x + c20 * b.y + c01 * b.z) * (1.f / Vec3::Dot(r0, c12));
            dir = (p - rays[i].origin).Normalized();
        }
        collision::WideBvhHit hit{};
        const bool expected = collision::WideBvhTraceClosest(tlas.data(), tlasCount, blas.data(), scene.BlasTriangles().data(),
                                                             instances.data(), rays[i].origin, dir, 0.f, 1e30f, hit, &full);
        const bool onTarget = expected && hit.instance == target;
        const bool got = collision::WideBvhTraceReaches(tlas.data(), tlasCount, blas.data(), scene.BlasTriangles().data(),
                                                        instances.data(), rays[i].origin, dir, target, &reach);
        mismatches += got != onTarget ? 1u : 0u;
        (onTarget ? reached : blocked) += 1u;
    }
    const double n = static_cast<double>(rays.size());
    std::fprintf(stdout, "  # test_gi.cpp: ray at an instance: %zu reach it, %zu do not, %zu mismatches; per ray %.1f nodes %.1f triangles (closest hit %.1f / %.1f)\n",
                 reached, blocked, mismatches, reach.nodesVisited / n, reach.triangleTests / n, full.nodesVisited / n, full.triangleTests / n);
    CHECK_EQ(ctx, mismatches, static_cast<size_t>(0u));
    CHECK(ctx, reached > rays.size() / 10u);
    CHECK(ctx, blocked > rays.size() / 10u);
    CHECK(ctx, reach.nodesVisited < full.nodesVisited);
    CHECK(ctx, !collision::WideBvhTraceReaches(tlas.data(), 0u, blas.data(), scene.BlasTriangles().data(), instances.data(),
                                               Vec3{}, Vec3{ 0.f, 0.f, 1.f }, 0u));
}

void TestWideTlasRotation(test::TestContext& ctx)
{
    const auto mesh = BuildShared(MakeCube(0.5f));
    std::vector<SceneBvhInstanceDesc> objects(1000);
    SceneBvh scene;
    size_t errors = 0, hits = 0, refits = 0;
    double elapsedUs = 0;
    for (unsigned frame = 0; frame < 260; ++frame)
    {
        for (unsigned i = 0; i < objects.size(); ++i)
        {
            const Vec3 position{ 2.f * (i % 40), 0.f, 2.f * (i / 40) };
            const auto rotation = Quat::FromEulerDeg(0.f, float(frame + i), 0.f);
            objects[i] = MakeInstance(i + 1u, mesh, Mat4::TRS(position, rotation, { 1.f, 1.f, 0.6f }), frame + 1u);
        }
        scene.Update(objects);
        // Skip uploads across the periodic rebuild, including the first
        // subsequent refit. The next upload must use the new topology.
        if (frame >= 240 && frame <= 242)
            continue;
        const auto start = std::chrono::steady_clock::now();
        const auto& wide = scene.WideTlasNodes(SceneBvh::WideUpdate::AllowRefit);
        const auto end = std::chrono::steady_clock::now();
        CHECK(ctx, wide.data() == scene.WideTlasNodes().data());
        if (scene.LastUpdate().kind == SceneBvhUpdateKind::Refit)
        {
            ++refits;
            elapsedUs += std::chrono::duration<double, std::micro>(end - start).count();
        }
        for (unsigned i = 0; i < 64; ++i)
        {
            const unsigned id = (i * 73 + frame * 11) % objects.size();
            const Vec3 origin{ 2.f * (id % 40) + 0.42f, 4.f, 2.f * (id / 40) + 0.15f };
            const Vec3 direction{ 0.f, -1.f, 0.f };
            SceneRayHit a{};
            collision::WideBvhHit b{};
            const bool binary = scene.TraceClosest(origin, direction, 0.f, 10.f, a);
            const bool gpuReference = collision::WideBvhTraceClosest(wide.data(), static_cast<uint32_t>(wide.size()),
                scene.WideBlasNodes().data(), scene.BlasTriangles().data(), scene.WideInstances().data(),
                origin, direction, 0.f, 10.f, b);
            hits += binary;
            errors += binary != gpuReference || (binary && (a.instance != b.instance || std::fabs(a.distance - b.t) > 1e-5f));
        }
    }
    CHECK(ctx, hits > 0 && hits < 257u * 64u);
    CHECK(ctx, refits > 240);
    CHECK_EQ(ctx, errors, size_t(0));
    std::fprintf(stdout, "  # Wide TLAS: %zu refits, %.2f us per wide update, %zu hits, %zu mismatches\n",
                 refits, elapsedUs / std::max<size_t>(1, refits), hits, errors);

    // Remove most instances without requesting the intermediate wide tree.
    objects.resize(2);
    scene.Update(objects);
    objects[0] = MakeInstance(1u, mesh, Mat4::Translation({ 0.01f, 0.f, 0.f }), 261u);
    scene.Update(objects);
    CHECK(ctx, scene.LastUpdate().kind == SceneBvhUpdateKind::Refit);
    CheckWideTreeCoversLeaves(ctx, scene.TlasNodes(), scene.WideTlasNodes(SceneBvh::WideUpdate::AllowRefit), 0u);
    scene.Clear();
    CHECK(ctx, scene.WideTlasNodes(SceneBvh::WideUpdate::AllowRefit).empty());
}

void TestWideBvhMatchesBinary(test::TestContext& ctx)
{
    using collision::Bvh4Node;
    using collision::WideBvhHit;
    const TestMesh grid = MakeGrid(24u, 4.f);
    const TestMesh cube = MakeCube(0.5f);
    const TestMesh sphere = MakeSphere(12u, 24u, 0.7f);
    const TestMesh triangle = MakeTriangle();   // BLAS whose root is a leaf
    const auto gridBlas = BuildShared(grid);
    const auto cubeBlas = BuildShared(cube);
    const auto sphereBlas = BuildShared(sphere);
    const auto triangleBlas = BuildShared(triangle);
    std::vector<SceneBvhInstanceDesc> descs;
    descs.push_back(MakeInstance(1u, gridBlas, Mat4::Identity()));
    for (uint32_t i = 0u; i < 60u; ++i)
    {
        const float x = static_cast<float>(i % 10u) * 1.1f - 5.f;
        const float z = static_cast<float>(i / 10u) * 1.1f - 3.f;
        const Vec3 scale = (i % 7u == 0u) ? Vec3{ -1.f, 0.6f, 1.3f } : Vec3{ 1.f, 1.f + 0.1f * static_cast<float>(i % 3u), 0.8f };
        const auto& blas = (i % 3u == 0u) ? cubeBlas : (i % 3u == 1u) ? sphereBlas : triangleBlas;
        descs.push_back(MakeInstance(10u + i, blas,
            Mat4::TRS(Vec3{ x, 0.6f + 0.3f * static_cast<float>(i % 4u), z },
                      Quat::FromEulerDeg(13.f * static_cast<float>(i), 29.f * static_cast<float>(i), 7.f * static_cast<float>(i)), scale)));
    }
    SceneBvh scene;
    scene.Update(descs);

    const auto& tlas = scene.WideTlasNodes();
    const auto& blas = scene.WideBlasNodes();
    const auto& instances = scene.WideInstances();
    CHECK(ctx, !tlas.empty());
    CHECK_EQ(ctx, instances.size(), static_cast<size_t>(scene.InstanceCount()));
    CheckWideTreeCoversLeaves(ctx, scene.TlasNodes(), tlas, 0u);
    // Each BLAS of the pool, at the offset its instances point to.
    for (const auto& b : { gridBlas, cubeBlas, sphereBlas, triangleBlas })
    {
        const uint32_t instance = scene.FindInstance(b == gridBlas ? 1u : b == cubeBlas ? 10u : b == sphereBlas ? 11u : 12u);
        CHECK(ctx, instance != UINT32_MAX);
        if (instance != UINT32_MAX)
            CheckWideTreeCoversLeaves(ctx, b->Nodes(), blas, instances[instance].blasNodeOffset);
    }

    std::vector<TestRay> rays = MakeRays(SceneBounds(scene), 4000u, 53u);
    size_t mismatches = 0u, anyMismatches = 0u, hits = 0u, overflows = 0u;
    uint64_t binaryNodes = 0u, wideNodes = 0u;
    for (size_t i = 0u; i < rays.size(); ++i)
    {
        const float tMax = (i % 3u == 0u) ? 2.5f : 1e30f;
        collision::BvhTraversalStats bs{}, ws{};
        SceneRayHit bh{};
        WideBvhHit wh{};
        const bool b = scene.TraceClosest(rays[i].origin, rays[i].dir, 0.f, tMax, bh, &bs);
        const bool w = collision::WideBvhTraceClosest(tlas.data(), static_cast<uint32_t>(tlas.size()), blas.data(),
                                                      scene.BlasTriangles().data(), instances.data(),
                                                      rays[i].origin, rays[i].dir, 0.f, tMax, wh, &ws);
        binaryNodes += bs.nodesVisited;
        wideNodes += ws.nodesVisited;
        overflows += ws.stackOverflows;
        hits += b ? 1u : 0u;
        if (b != w || (b && (std::fabs(bh.distance - wh.t) > 1e-5f * std::max(1.f, bh.distance) ||
                             (bh.instance != wh.instance && std::fabs(bh.distance - wh.t) > 0.f))))
            ++mismatches;
        const bool ba = scene.TraceAny(rays[i].origin, rays[i].dir, 0.f, tMax);
        const bool wa = collision::WideBvhTraceAny(tlas.data(), static_cast<uint32_t>(tlas.size()), blas.data(),
                                                   scene.BlasTriangles().data(), instances.data(),
                                                   rays[i].origin, rays[i].dir, 0.f, tMax);
        anyMismatches += ba != wa ? 1u : 0u;
    }
    std::fprintf(stdout, "  # test_gi.cpp: wide BVH: %zu rays, %zu hits, %zu / %zu mismatches, nodes per ray %.1f (binary %.1f)\n",
                 rays.size(), hits, mismatches, anyMismatches,
                 static_cast<double>(wideNodes) / static_cast<double>(rays.size()),
                 static_cast<double>(binaryNodes) / static_cast<double>(rays.size()));
    CHECK(ctx, hits > rays.size() / 4u);
    CHECK_EQ(ctx, mismatches, static_cast<size_t>(0u));
    CHECK_EQ(ctx, anyMismatches, static_cast<size_t>(0u));
    CHECK_EQ(ctx, overflows, static_cast<size_t>(0u));
    CHECK(ctx, wideNodes * 10u < binaryNodes * 7u);   // the point of it

    // A move (refit) reaches the wide arrays: the translated cube is hit where it went.
    const uint64_t before = scene.Version();
    descs[1] = MakeInstance(10u, cubeBlas, Mat4::Translation(Vec3{ 0.f, 20.f, 0.f }), 2u);
    scene.Update(descs);
    CHECK(ctx, scene.Version() != before);
    {
        const auto& t2 = scene.WideTlasNodes();
        const auto& i2 = scene.WideInstances();
        WideBvhHit wh{};
        CHECK(ctx, collision::WideBvhTraceClosest(t2.data(), static_cast<uint32_t>(t2.size()), scene.WideBlasNodes().data(),
                                                  scene.BlasTriangles().data(), i2.data(),
                                                  Vec3{ 0.f, 30.f, 0.f }, Vec3{ 0.f, -1.f, 0.f }, 0.f, 100.f, wh));
        CHECK(ctx, std::fabs(wh.t - 9.5f) < 1e-4f);   // top face at y = 20.5
        CHECK_EQ(ctx, i2[wh.instance].entity, scene.Instances()[scene.FindInstance(10u)].entity);
    }

    // One instance of a one-triangle BLAS: both roots are leaves.
    std::vector<SceneBvhInstanceDesc> single{ MakeInstance(7u, triangleBlas, Mat4::Identity()) };
    SceneBvh one;
    one.Update(single);
    CHECK_EQ(ctx, one.WideTlasNodes().size(), static_cast<size_t>(1u));
    CHECK_EQ(ctx, one.WideBlasNodes().size(), static_cast<size_t>(1u));
    {
        SceneRayHit bh{};
        WideBvhHit wh{};
        const Vec3 o{ 0.25f, 0.25f, -1.f }, d{ 0.f, 0.f, 1.f };
        const bool b = one.TraceClosest(o, d, 0.f, 10.f, bh);
        const bool w = collision::WideBvhTraceClosest(one.WideTlasNodes().data(), 1u, one.WideBlasNodes().data(),
                                                      one.BlasTriangles().data(), one.WideInstances().data(),
                                                      o, d, 0.f, 10.f, wh);
        CHECK_EQ(ctx, b, w);
        CHECK(ctx, !b || std::fabs(bh.distance - wh.t) < 1e-6f);
    }
    // Emptied scene: nothing to trace.
    one.Update({});
    CHECK(ctx, one.WideTlasNodes().empty());
    CHECK(ctx, !collision::WideBvhTraceAny(one.WideTlasNodes().data(), 0u, one.WideBlasNodes().data(),
                                           one.BlasTriangles().data(), one.WideInstances().data(),
                                           Vec3{}, Vec3{ 0.f, 0.f, 1.f }, 0.f, 100.f));
}

// Deep trees for the wide BVH stack bound (collision/WideBvh.hpp): a TLAS and a
// BLAS that are binary chains ("caterpillars"). Every box contains the ray
// x = y = 0.5 along +z; the decoy triangles cover only x + y <= 0 and are
// missed. Deeper levels are nearer, so the traversal keeps the far siblings on
// the stack, and the only triangle that is hit lies in the farthest leaf of the
// last level of both trees. Before the depth bound the stack (48 entries)
// overflowed there and dropped exactly that leaf: no hit at all.
struct DeepBvhScene
{
    std::vector<collision::BvhNode> tlasBinary, blasBinary, decoyBinary;
    std::vector<collision::Bvh4Node> tlas, blas;
    std::vector<collision::BvhTriangle> triangles;
    std::vector<collision::GpuBvhInstance> instances;
    collision::WideBvhBuildResult tlasResult{}, blasResult{};
    float targetT = 0.f;
};

collision::BvhTriangle DeepTriangle(float x0, float y0, float x1, float y1, float x2, float y2, float z)
{
    collision::BvhTriangle t{};
    t.v0[0] = x0; t.v0[1] = y0; t.v0[2] = z;
    t.v1[0] = x1; t.v1[1] = y1; t.v1[2] = z;
    t.v2[0] = x2; t.v2[1] = y2; t.v2[2] = z;
    return t;
}

// Binary chain: node i (inner) has leaf i on the left and node i + 1 on the
// right; the last inner node has two leaves. leafBox(i) gives leaf i's box,
// leafA(i) its `a`; boxes of inner nodes are the unions.
template <typename LeafBox, typename LeafA>
std::vector<collision::BvhNode> MakeBinaryChain(uint32_t innerCount, LeafBox leafBox, LeafA leafA)
{
    // Layout: 0 = root; the children of inner node i are at 1 + 2i (leaf i) and
    // 2 + 2i (inner i + 1, or the last leaf).
    std::vector<collision::BvhNode> nodes(1u + 2u * innerCount);
    for (uint32_t i = 0u; i <= innerCount; ++i)
    {
        const uint32_t index = i < innerCount ? 1u + 2u * i : 2u * innerCount;
        collision::BvhNode& leaf = nodes[index];
        leafBox(i, leaf.min, leaf.max);
        leaf.a = leafA(i);
        leaf.count = 1u;
    }
    for (uint32_t i = innerCount; i-- > 0u;)
    {
        const uint32_t index = i == 0u ? 0u : 2u * i;
        collision::BvhNode& n = nodes[index];
        n.a = 1u + 2u * i;
        n.count = 0u;
        const collision::BvhNode& l = nodes[n.a];
        const collision::BvhNode& r = nodes[n.a + 1u];
        for (int k = 0; k < 3; ++k)
        {
            n.min[k] = std::min(l.min[k], r.min[k]);
            n.max[k] = std::max(l.max[k], r.max[k]);
        }
    }
    return nodes;
}

DeepBvhScene MakeDeepBvhScene(uint32_t depth, const collision::WideBvhBuildOptions& tlasOptions,
                              const collision::WideBvhBuildOptions& blasOptions)
{
    DeepBvhScene s;
    // BLAS: leaves 0..depth-1 decoys from z = 1000 down to 600, leaf `depth` the
    // target at z = 5000. TLAS decoys from z = 500 down to 100.
    const float step = 400.f / static_cast<float>(depth);
    for (uint32_t i = 0u; i < depth; ++i)
        s.triangles.push_back(DeepTriangle(-1.f, -1.f, 1.f, -1.f, -1.f, 1.f, 1000.f - step * static_cast<float>(i)));
    s.triangles.push_back(DeepTriangle(-1.f, -1.f, 3.f, -1.f, -1.f, 3.f, 5000.f));
    s.targetT = 5000.f;
    const auto triBox = [&](uint32_t i, float mn[3], float mx[3])
    {
        const collision::BvhTriangle& t = s.triangles[i];
        for (int k = 0; k < 3; ++k)
        {
            mn[k] = std::min({ t.v0[k], t.v1[k], t.v2[k] });
            mx[k] = std::max({ t.v0[k], t.v1[k], t.v2[k] });
        }
    };
    s.blasBinary = MakeBinaryChain(depth, triBox, [](uint32_t i) { return i; });
    // Decoy BLAS for the other instances: one triangle at z = 0 (root is a leaf).
    const uint32_t decoyTriangle = static_cast<uint32_t>(s.triangles.size());
    s.triangles.push_back(DeepTriangle(-1.f, -1.f, 1.f, -1.f, -1.f, 1.f, 0.f));
    s.decoyBinary.resize(1u);
    triBox(decoyTriangle, s.decoyBinary[0].min, s.decoyBinary[0].max);
    s.decoyBinary[0].a = 0u;
    s.decoyBinary[0].count = 1u;

    s.blasResult = collision::AppendWideBvh(s.blasBinary, s.blas, blasOptions);
    const uint32_t decoyOffset = static_cast<uint32_t>(s.blas.size());
    collision::AppendWideBvh(s.decoyBinary, s.blas, blasOptions);

    // Instances 0..depth-1: the decoy triangle moved to z = 500 - step * j;
    // instance `depth`: the deep BLAS in place.
    for (uint32_t j = 0u; j <= depth; ++j)
    {
        collision::GpuBvhInstance inst{};
        const bool deep = j == depth;
        const float z = deep ? 0.f : 500.f - step * static_cast<float>(j);
        const float w2o[12] = { 1.f, 0.f, 0.f, 0.f,  0.f, 1.f, 0.f, 0.f,  0.f, 0.f, 1.f, -z };
        const float o2w[12] = { 1.f, 0.f, 0.f, 0.f,  0.f, 1.f, 0.f, 0.f,  0.f, 0.f, 1.f, z };
        std::copy(std::begin(w2o), std::end(w2o), inst.worldToObject);
        std::copy(std::begin(o2w), std::end(o2w), inst.objectToWorld);
        inst.blasNodeOffset = deep ? 0u : decoyOffset;
        inst.blasTriangleOffset = deep ? 0u : decoyTriangle;
        inst.entity = j;
        s.instances.push_back(inst);
    }
    const auto instanceBox = [&](uint32_t j, float mn[3], float mx[3])
    {
        if (j == depth)
        {
            for (int k = 0; k < 3; ++k) { mn[k] = s.blasBinary[0].min[k]; mx[k] = s.blasBinary[0].max[k]; }
            return;
        }
        const float z = 500.f - step * static_cast<float>(j);
        mn[0] = -1.f; mn[1] = -1.f; mn[2] = z;
        mx[0] = 1.f; mx[1] = 1.f; mx[2] = z;
    };
    s.tlasBinary = MakeBinaryChain(depth, instanceBox, [](uint32_t j) { return j; });
    s.tlasResult = collision::AppendWideBvh(s.tlasBinary, s.tlas, tlasOptions);
    return s;
}

// Two coinciding triangles and one behind them. The later of two equally far hits
// counts, so the order of equal keys picks the material: it must be that of the
// sorting network in Bvh4HitOrder (scene_bvh_trace.hlsl), which visits slot 1 last.
void TestWideBvhTiesMatchShader(test::TestContext& ctx)
{
    const auto slot = [](collision::Bvh4Node& n, uint32_t i, float z, uint32_t child, uint32_t count)
    {
        n.minX[i] = 0.f; n.minY[i] = 0.f; n.minZ[i] = z;
        n.maxX[i] = 1.f; n.maxY[i] = 1.f; n.maxZ[i] = z;
        n.child[i] = child;
        n.count[i] = count;
    };
    const auto empty = []
    {
        collision::Bvh4Node n{};
        for (uint32_t i = 0u; i < 4u; ++i)
            n.child[i] = collision::kBvh4EmptyChild;
        return n;
    };
    collision::Bvh4Node tlas = empty(), blas = empty();
    slot(blas, 0u, 0.f, 0u, 1u);
    collision::BvhTriangle tri{};
    tri.v1[0] = 1.f;
    tri.v2[1] = 1.f;
    collision::GpuBvhInstance instances[3]{};
    const float z[3] = { 1.f, 1.f, 5.f };
    for (uint32_t i = 0u; i < 3u; ++i)
    {
        slot(tlas, i, z[i], i, 1u);
        for (uint32_t r = 0u; r < 3u; ++r)
            instances[i].worldToObject[r * 5u] = 1.f;
        instances[i].worldToObject[11] = -z[i];
    }
    collision::WideBvhHit hit{};
    CHECK(ctx, collision::WideBvhTraceClosest(&tlas, 1u, &blas, &tri, instances, Vec3{ 0.25f, 0.25f, 0.f },
                                              Vec3{ 0.f, 0.f, 1.f }, 0.f, 10.f, hit));
    CHECK(ctx, hit.t == 1.f);
    CHECK_EQ(ctx, hit.instance, 1u);
}

void TestWideBvhDeepTreesKeepHits(test::TestContext& ctx)
{
    using collision::WideBvhHit;
    const Vec3 origin{ 0.5f, 0.5f, -1.f }, dir{ 0.f, 0.f, 1.f };
    const float expectedT = 5001.f;
    for (const uint32_t depth : { 16u, 48u, 60u, 200u, 2000u })
    {
        const DeepBvhScene s = MakeDeepBvhScene(depth, collision::kWideTlasOptions, collision::kWideBlasOptions);
        CHECK(ctx, s.tlasResult.depth >= 1u && s.tlasResult.depth <= collision::kBvh4MaxTlasDepth);
        CHECK(ctx, s.blasResult.depth >= 1u && s.blasResult.depth <= collision::kBvh4MaxBlasDepth);
        CHECK_EQ(ctx, s.tlasResult.nodes, static_cast<uint32_t>(s.tlas.size()));
        CheckWideTreeCoversLeaves(ctx, s.tlasBinary, s.tlas, 0u);
        CheckWideTreeCoversLeaves(ctx, s.blasBinary, s.blas, 0u);
        // TLAS leaves stay one instance each.
        for (const collision::Bvh4Node& n : s.tlas)
            for (uint32_t i = 0u; i < 4u; ++i)
                if (n.child[i] != collision::kBvh4EmptyChild && n.count[i] > 0u)
                    CHECK_EQ(ctx, n.count[i], 1u);

        collision::BvhTraversalStats stats{};
        WideBvhHit hit{};
        const bool found = collision::WideBvhTraceClosest(s.tlas.data(), static_cast<uint32_t>(s.tlas.size()), s.blas.data(),
                                                          s.triangles.data(), s.instances.data(), origin, dir, 0.f, 1e30f, hit, &stats);
        CHECK(ctx, found);
        CHECK(ctx, std::fabs(hit.t - expectedT) < 1e-2f);
        CHECK_EQ(ctx, hit.instance, depth);
        CHECK_EQ(ctx, stats.stackOverflows, 0u);
        CHECK(ctx, stats.maxStackDepth <= 3u * (s.tlasResult.depth + s.blasResult.depth) + 1u);
        collision::BvhTraversalStats anyStats{};
        CHECK(ctx, collision::WideBvhTraceAny(s.tlas.data(), static_cast<uint32_t>(s.tlas.size()), s.blas.data(),
                                              s.triangles.data(), s.instances.data(), origin, dir, 0.f, 1e30f, &anyStats));
        CHECK_EQ(ctx, anyStats.stackOverflows, 0u);
        // A ray that misses everything: no hit, still no overflow.
        collision::BvhTraversalStats missStats{};
        CHECK(ctx, !collision::WideBvhTraceAny(s.tlas.data(), static_cast<uint32_t>(s.tlas.size()), s.blas.data(),
                                               s.triangles.data(), s.instances.data(), Vec3{ 1.5f, 1.5f, -1.f }, dir, 0.f, 1e30f, &missStats));
        CHECK_EQ(ctx, missStats.stackOverflows, 0u);
        std::fprintf(stdout, "  # test_gi.cpp: deep wide BVH, chain %u: TLAS depth %u, BLAS depth %u, max stack %u of %u\n",
                     depth, s.tlasResult.depth, s.blasResult.depth, stats.maxStackDepth, collision::kBvh4TraversalStackSize);
    }

    // Tight limits: the BLAS merges neighbouring triangle ranges to fit; the
    // TLAS cannot (one instance per leaf) and reports the depth it needs.
    {
        const DeepBvhScene s = MakeDeepBvhScene(100u, collision::WideBvhBuildOptions{ 2u, false },
                                                collision::WideBvhBuildOptions{ 2u, true });
        CHECK(ctx, s.blasResult.depth <= 2u);
        CHECK_EQ(ctx, s.tlasResult.depth, 4u);   // 101 leaves: 4^3 < 101 <= 4^4
        CheckWideTreeCoversLeaves(ctx, s.blasBinary, s.blas, 0u);
        CheckWideTreeCoversLeaves(ctx, s.tlasBinary, s.tlas, 0u);
        WideBvhHit hit{};
        collision::BvhTraversalStats stats{};
        CHECK(ctx, collision::WideBvhTraceClosest(s.tlas.data(), static_cast<uint32_t>(s.tlas.size()), s.blas.data(),
                                                  s.triangles.data(), s.instances.data(), origin, dir, 0.f, 1e30f, hit, &stats));
        CHECK(ctx, std::fabs(hit.t - expectedT) < 1e-2f);
        CHECK_EQ(ctx, stats.stackOverflows, 0u);
    }

    // Normal trees keep their collapse: a balanced mesh BVH is far below the limit.
    {
        const TestMesh grid = MakeGrid(64u, 4.f);
        const auto blas = BuildShared(grid);
        std::vector<collision::Bvh4Node> wide;
        const collision::WideBvhBuildResult r = collision::AppendWideBvh(blas->Nodes(), wide, collision::kWideBlasOptions);
        CHECK(ctx, r.depth < collision::kBvh4MaxBlasDepth);
        CheckWideTreeCoversLeaves(ctx, blas->Nodes(), wide, 0u);
    }
}

// Trees from KROM's own builders that overflowed the old stack (48 entries,
// collapse without a depth bound): triangles of strongly different sizes,
// closely stacked. Triangle i lies at z = 0.001 i, covers x, y >= -s, x + y <= 0
// with s = 0.01 * growth^i: the SAH split peels off the largest one at each
// level, so the binary tree is about as deep as there are triangles, and every
// box contains the rays near the z axis.
TestMesh MakeStaggeredMesh(uint32_t count, float growth)
{
    TestMesh m;
    float s = 0.01f;
    for (uint32_t i = 0u; i < count; ++i, s *= growth)
    {
        const float z = 0.001f * static_cast<float>(i);
        const uint32_t base = static_cast<uint32_t>(m.positions.size() / 3u);
        const float v[9] = { -s, -s, z,  s, -s, z,  -s, s, z };
        m.positions.insert(m.positions.end(), std::begin(v), std::end(v));
        m.indices.insert(m.indices.end(), { base, base + 1u, base + 2u });
    }
    return m;
}

// Instances of strongly different scales around the origin, closely stacked.
std::vector<SceneBvhInstanceDesc> MakeStaggeredInstances(const std::shared_ptr<const MeshBvh>& blas, uint32_t count)
{
    std::vector<SceneBvhInstanceDesc> descs;
    float scale = 1.f;
    for (uint32_t j = 0u; j < count; ++j, scale *= 1.3f)
        descs.push_back(MakeInstance(100u + j, blas,
            Mat4::TRS(Vec3{ 0.f, 0.f, 0.0005f * static_cast<float>(j) }, Quat::Identity(), Vec3{ scale, scale, 1.f })));
    return descs;
}

// Rays along the z axis near it (some hit, some miss), and a few tilted ones.
std::vector<TestRay> MakeStaggeredRays(size_t count, uint32_t seed)
{
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> u(-1.f, 1.f);
    std::vector<TestRay> rays;
    for (size_t i = 0u; i < count; ++i)
    {
        // From below (every second ray) the small triangles deep in the tree come
        // first and the large ones peeled off above them wait on the stack.
        const float r = (i % 3u == 0u) ? 0.002f : (i % 3u == 1u) ? 0.05f : 2.f;
        const float up = (i % 2u == 0u) ? 1.f : -1.f;
        Vec3 dir{ 0.f, 0.f, up };
        if (i % 5u == 4u)
            dir = Vec3{ 0.05f * u(rng), 0.05f * u(rng), up }.Normalized();
        rays.push_back({ Vec3{ r * u(rng), r * u(rng), -5.f * up }, dir });
    }
    return rays;
}

// Closest hit over every triangle of every instance (no BVH).
float BruteForceWide(const std::vector<collision::GpuBvhInstance>& instances, const std::vector<collision::BvhTriangle>& pool,
                     uint32_t trianglesPerInstance, const Vec3& o, const Vec3& d)
{
    float best = -1.f;
    for (const collision::GpuBvhInstance& inst : instances)
    {
        const float* r = inst.worldToObject;
        const Vec3 lo{ r[0] * o.x + r[1] * o.y + r[2] * o.z + r[3], r[4] * o.x + r[5] * o.y + r[6] * o.z + r[7],
                       r[8] * o.x + r[9] * o.y + r[10] * o.z + r[11] };
        const Vec3 ld{ r[0] * d.x + r[1] * d.y + r[2] * d.z, r[4] * d.x + r[5] * d.y + r[6] * d.z,
                       r[8] * d.x + r[9] * d.y + r[10] * d.z };
        for (uint32_t k = 0u; k < trianglesPerInstance; ++k)
        {
            float t = 0.f, u = 0.f, v = 0.f;
            if (collision::BvhRayTriangle(pool[inst.blasTriangleOffset + k], lo, ld, 0.f, best < 0.f ? 1e30f : best, t, u, v))
                best = t;
        }
    }
    return best;
}

void TestWideBvhStaggeredBuildsKeepHits(test::TestContext& ctx)
{
    // oldOverflow: the old build needs more than the old 48 entries here.
    struct Case { const char* name; uint32_t triangles; float growth; uint32_t instances; bool oldOverflow; };
    const Case cases[] = {
        { "1 mesh, 231 triangles", 231u, 1.05f, 1u, false },
        { "1 mesh, 256 triangles", 256u, 1.08f, 1u, false },
        { "40 instances, 139 triangles", 139u, 1.06f, 40u, true },
        { "1 mesh, 2000 triangles", 2000u, 1.01f, 1u, true },
    };
    for (const Case& c : cases)
    {
        const TestMesh mesh = MakeStaggeredMesh(c.triangles, c.growth);
        const auto blas = BuildShared(mesh);
        SceneBvh scene;
        scene.Update(c.instances == 1u ? std::vector<SceneBvhInstanceDesc>{ MakeInstance(1u, blas, Mat4::Identity()) }
                                       : MakeStaggeredInstances(blas, c.instances));
        const auto& tlas = scene.WideTlasNodes();
        const auto& wideBlas = scene.WideBlasNodes();
        const auto& instances = scene.WideInstances();
        const uint32_t trianglesPerInstance = static_cast<uint32_t>(blas->Triangles().size());
        // The old build: the same collapse without a depth bound (maxDepth never
        // reached). Its stack need shows the case overflowed the old 48 entries.
        std::vector<collision::Bvh4Node> oldTlas, oldBlas;
        collision::AppendWideBvh(scene.TlasNodes(), oldTlas, collision::WideBvhBuildOptions{ 1000u, false });
        std::vector<collision::GpuBvhInstance> oldInstances = instances;
        for (collision::GpuBvhInstance& inst : oldInstances)
            inst.blasNodeOffset = 0u;   // one BLAS
        collision::AppendWideBvh(blas->Nodes(), oldBlas, collision::WideBvhBuildOptions{ 1000u, true });
        size_t mismatches = 0u, anyMismatches = 0u, hits = 0u, overflows = 0u;
        uint32_t maxStack = 0u, oldMaxStack = 0u;
        for (const TestRay& ray : MakeStaggeredRays(3000u, 17u))
        {
            {
                collision::BvhTraversalStats oldStats{};
                collision::WideBvhHit oldHit{};
                (void)collision::WideBvhTraceClosest(oldTlas.data(), static_cast<uint32_t>(oldTlas.size()), oldBlas.data(),
                                                     scene.BlasTriangles().data(), oldInstances.data(),
                                                     ray.origin, ray.dir, 0.f, 1e30f, oldHit, &oldStats);
                oldMaxStack = std::max(oldMaxStack, oldStats.maxStackDepth + oldStats.stackOverflows);
            }
            const float ref = BruteForceWide(instances, scene.BlasTriangles(), trianglesPerInstance, ray.origin, ray.dir);
            collision::BvhTraversalStats stats{}, anyStats{};
            collision::WideBvhHit hit{};
            const bool w = collision::WideBvhTraceClosest(tlas.data(), static_cast<uint32_t>(tlas.size()), wideBlas.data(),
                                                          scene.BlasTriangles().data(), instances.data(),
                                                          ray.origin, ray.dir, 0.f, 1e30f, hit, &stats);
            const bool a = collision::WideBvhTraceAny(tlas.data(), static_cast<uint32_t>(tlas.size()), wideBlas.data(),
                                                      scene.BlasTriangles().data(), instances.data(),
                                                      ray.origin, ray.dir, 0.f, 1e30f, &anyStats);
            hits += ref >= 0.f ? 1u : 0u;
            overflows += stats.stackOverflows + anyStats.stackOverflows;
            maxStack = std::max(maxStack, stats.maxStackDepth);
            if (w != (ref >= 0.f) || (w && !SameDistance(hit.t, ref)))
                ++mismatches;
            anyMismatches += a != (ref >= 0.f) ? 1u : 0u;
        }
        std::fprintf(stdout, "  # test_gi.cpp: staggered %s: binary BLAS depth %u, %zu hits, %zu / %zu mismatches, "
                     "%zu overflows, max stack %u of %u (old build: %u)\n", c.name, blas->BuildStats().maxDepth, hits,
                     mismatches, anyMismatches, overflows, maxStack, collision::kBvh4TraversalStackSize, oldMaxStack);
        if (c.oldOverflow)
            CHECK(ctx, oldMaxStack > 48u);   // a real case of the bug: hits were lost with the old stack
        CHECK(ctx, hits > 100u);
        CHECK(ctx, maxStack <= collision::kBvh4TraversalStackSize);
        CHECK_EQ(ctx, mismatches, static_cast<size_t>(0u));
        CHECK_EQ(ctx, anyMismatches, static_cast<size_t>(0u));
        CHECK_EQ(ctx, overflows, static_cast<size_t>(0u));
    }
}

void TestMeshSceneBvhFromWorld(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry components;
    RegisterCoreComponents(components);
    RegisterMeshRendererComponents(components);
    ecs::World world(components);
    Scene scene(world);
    assets::AssetRegistry registry;

    const auto makeMesh = [&](const char* path, const TestMesh& m, bool skinned)
    {
        auto asset = std::make_unique<assets::MeshAsset>();
        asset->state = assets::AssetState::Loaded;
        assets::SubMeshData sub;
        sub.positions = m.positions;
        sub.indices = m.indices;
        if (skinned)
        {
            sub.boneWeights.assign(m.positions.size() / 3u * 4u, 0.25f);
            sub.boneIndices.assign(m.positions.size() / 3u * 4u, 0u);
        }
        asset->submeshes.push_back(sub);
        asset->submeshes.push_back(sub);   // second submesh: second instance
        return registry.GetOrAddMesh(path, std::move(asset));
    };
    const MeshHandle cubeMesh = makeMesh("gi_cube.mesh", MakeCube(0.5f), false);
    const MeshHandle skinnedMesh = makeMesh("gi_skinned.mesh", MakeCube(0.5f), true);

    std::vector<EntityID> cubes;
    for (int i = 0; i < 3; ++i)
    {
        const EntityID e = scene.CreateEntity("Cube");
        world.Add<MeshComponent>(e, cubeMesh);
        scene.SetLocalPosition(e, Vec3{ static_cast<float>(i) * 3.f, 0.f, 0.f });
        cubes.push_back(e);
    }
    const EntityID skinned = scene.CreateEntity("Skinned");
    world.Add<MeshComponent>(skinned, skinnedMesh);
    const EntityID hidden = scene.CreateEntity("Hidden");
    world.Add<MeshComponent>(hidden, cubeMesh).visible = false;
    // Editor gizmo (light icon, transform arrows): not scene geometry.
    const EntityID gizmo = scene.CreateEntity("Gizmo");
    world.Add<MeshComponent>(gizmo, cubeMesh).layerMask = renderer::LAYER_EDITOR_GIZMO;
    scene.PropagateTransforms();

    jobs::JobSystem jobSystem;
    jobSystem.Initialize(2u);
    mesh_renderer::MeshSceneBvh meshBvh(&jobSystem);
    meshBvh.Update(world, registry);
    // Casters the BVH lacks: the skinned one, and cubes whose BLAS is still building.
    CHECK(ctx, !meshBvh.MissingCasters().empty());
    CHECK(ctx, meshBvh.MissingCasters().size() <= 4u);
    meshBvh.WaitForBlasBuilds();
    meshBvh.Update(world, registry);
    // Built: only the skinned mesh is left, once (not per submesh); hidden and gizmo never count.
    CHECK_EQ(ctx, meshBvh.MissingCasters().size(), static_cast<size_t>(1u));
    if (!meshBvh.MissingCasters().empty())
    {
        const auto& box = meshBvh.MissingCasters()[0];
        CHECK(ctx, box.extents.x > 0.f && box.extents.y > 0.f && box.extents.z > 0.f);
        CHECK(ctx, std::fabs(box.center.x) < 1e-4f && std::fabs(box.center.z) < 1e-4f);
    }
    // A skinned mesh that casts no shadow is not missed.
    world.Get<MeshComponent>(skinned)->castShadows = false;
    meshBvh.Update(world, registry);
    CHECK_EQ(ctx, meshBvh.MissingCasters().size(), static_cast<size_t>(0u));
    world.Get<MeshComponent>(skinned)->castShadows = true;
    meshBvh.Update(world, registry);
    CHECK_EQ(ctx, meshBvh.MissingCasters().size(), static_cast<size_t>(1u));
    // 3 visible cubes x 2 submeshes; one BLAS per (mesh, submesh); skinned and hidden left out.
    CHECK_EQ(ctx, meshBvh.Scene().InstanceCount(), 6u);
    CHECK_EQ(ctx, meshBvh.CachedBlasCount(), static_cast<size_t>(2u));
    CHECK_EQ(ctx, meshBvh.PendingBlasBuilds(), 0u);
    CHECK_EQ(ctx, meshBvh.Scene().FindInstance(mesh_renderer::MeshSceneBvh::InstanceKey(skinned, 0u)), UINT32_MAX);
    CHECK_EQ(ctx, meshBvh.Scene().FindInstance(mesh_renderer::MeshSceneBvh::InstanceKey(hidden, 0u)), UINT32_MAX);
    CHECK_EQ(ctx, meshBvh.Scene().FindInstance(mesh_renderer::MeshSceneBvh::InstanceKey(gizmo, 0u)), UINT32_MAX);

    SceneRayHit hit{};
    CHECK(ctx, meshBvh.Scene().TraceClosest(Vec3{ 6.f, 5.f, 0.f }, Vec3{ 0.f, -1.f, 0.f }, 0.f, 100.f, hit));
    CHECK_EQ(ctx, hit.entity, cubes[2].value);

    // Unchanged world: no new version after the resting phase.
    for (uint32_t i = 0u; i <= SceneBvh::kRestingFrames; ++i)
    {
        scene.PropagateTransforms();
        meshBvh.Update(world, registry);
    }
    const uint64_t settled = meshBvh.Scene().Version();
    // A gizmo rescaled every frame (as the editor does) must not touch the BVH.
    scene.SetLocalScale(gizmo, Vec3{ 3.f, 3.f, 3.f });
    scene.PropagateTransforms();
    meshBvh.Update(world, registry);
    CHECK_EQ(ctx, meshBvh.Scene().Version(), settled);
    CHECK(ctx, meshBvh.Scene().Changes().empty());

    // Move one cube through the transform: both its submesh instances move.
    scene.SetLocalPosition(cubes[0], Vec3{ 0.f, 10.f, 0.f });
    scene.PropagateTransforms();
    meshBvh.Update(world, registry);
    CHECK_EQ(ctx, meshBvh.Scene().Changes().size(), static_cast<size_t>(2u));
    CHECK(ctx, meshBvh.Scene().Version() > settled);
    CHECK(ctx, meshBvh.Scene().TraceClosest(Vec3{ 0.f, 20.f, 0.f }, Vec3{ 0.f, -1.f, 0.f }, 0.f, 100.f, hit));
    CHECK(ctx, std::fabs(hit.distance - 9.5f) < 1e-4f);

    // Nothing changes after the move: the next update reports no change (the
    // dirty boxes of the move are not given again) and the moved cube comes to
    // rest; only then the updates are skipped.
    CHECK(ctx, !meshBvh.Scene().Settled());
    meshBvh.Update(world, registry);
    CHECK(ctx, meshBvh.Scene().Changes().empty());
    for (uint32_t i = 0u; i < SceneBvh::kRestingFrames; ++i)
        meshBvh.Update(world, registry);
    CHECK(ctx, meshBvh.Scene().Settled());
    const uint32_t movedIndex = meshBvh.Scene().FindInstance(mesh_renderer::MeshSceneBvh::InstanceKey(cubes[0], 0u));
    CHECK(ctx, movedIndex != UINT32_MAX &&
               (meshBvh.Scene().Instances()[movedIndex].flags & collision::kSceneBvhInstanceResting) != 0u);

    // Destroy one: its instances are removed.
    world.DestroyEntity(cubes[1]);
    scene.PropagateTransforms();
    meshBvh.Update(world, registry);
    CHECK_EQ(ctx, meshBvh.Scene().InstanceCount(), 4u);
    jobSystem.Shutdown();

    // Without a job system the BLAS are built right away.
    mesh_renderer::MeshSceneBvh direct;
    direct.Update(world, registry);
    CHECK_EQ(ctx, direct.Scene().InstanceCount(), 4u);
}

void TestSharedSceneBvh(test::TestContext& ctx)
{
    namespace sb = engine::renderer::addons::scene_bvh;
    null_backend::NullDevice device;
    CHECK(ctx, device.Initialize(IDevice::DeviceDesc{}));
    ecs::ComponentMetaRegistry components;
    RegisterCoreComponents(components);
    RegisterMeshRendererComponents(components);
    ecs::World world(components);
    Scene scene(world);
    assets::AssetRegistry registry;
    const auto triangle = MakeTriangle();
    auto asset = std::make_unique<assets::MeshAsset>();
    asset->state = assets::AssetState::Loaded;
    auto& sub = asset->submeshes.emplace_back();
    sub.positions = triangle.positions;
    sub.indices = triangle.indices;
    const EntityID id = scene.CreateEntity("BVH caster");
    world.Add<MeshComponent>(id, registry.GetOrAddMesh("shadow.mesh", std::move(asset)));
    MaterialSystem materials;
    MaterialDesc desc{};
    desc.name = "Masked";
    desc.renderPolicy.cull.doubleSided = true;
    desc.renderPolicy.alphaTest = true;
    const MaterialHandle material = materials.RegisterMaterial(desc);
    world.Add<MaterialComponent>(id, material);
    scene.PropagateTransforms();

    RenderSceneSnapshot snapshot;
    RenderView view{};
    view.enableDepthPrepass = true;
    SceneExtractionContext extraction(world, snapshot, &view);
    extraction.assetRegistry = &registry;
    extraction.materials = &materials;
    sb::SceneBvhResources resources;
    bool gi = false;
    resources.RegisterUser(sb::User::Gi, [&gi] { return gi; });
    CHECK(ctx, !resources.Update(device, extraction));
    CHECK_EQ(ctx, resources.WorldCount(), 0u);
    resources.RegisterUser(sb::User::Shadows, [] { return true; });
    auto first = resources.Update(device, extraction);
    CHECK(ctx, first && first->gpu.instances.IsValid() && first->gpu.instanceCount == 1u);
    if (!first || first->gpu.instanceCount != 1u)
    {
        resources.Release(device);
        device.Shutdown();
        return;
    }
    const auto& bvh = first->bvh.Scene();
    CHECK_EQ(ctx, resources.MaterialIds().size(), 1u);
    CHECK(ctx, !resources.MaterialIds().empty() && resources.MaterialIds()[0] == material.value);
    const auto mask = collision::kSceneBvhInstanceDoubleSided | collision::kSceneBvhInstanceAlphaTest;
    CHECK_EQ(ctx, bvh.WideInstances()[0].flags & mask, mask);
    // No opacity map here. The uploaded mode decides even with the material flag.
    CHECK(ctx, first->gpu.opaqueOnly);
    gi = true;
    RenderView other = view;
    SceneExtractionContext second(world, snapshot, &other);
    second.assetRegistry = &registry;
    second.materials = &materials;
    CHECK(ctx, resources.Update(device, second) == first);
    CHECK_EQ(ctx, first->updates, 1ull);
    CHECK_EQ(ctx, first->gpu.uploads, 1u);
    CHECK_EQ(ctx, bvh.Changes().size(), 1u);
    resources.UnregisterUser(sb::User::Shadows);
    for (uint32_t i = 0u; i <= SceneBvh::kRestingFrames; ++i)
    {
        ++extraction.frameId;
        CHECK(ctx, resources.Update(device, extraction) == first);
    }
    CHECK(ctx, bvh.Settled());
    const uint64_t before = bvh.Version(), geometry = bvh.GeometryVersion(), pool = bvh.BlasPoolVersion();
    const auto uploads = first->gpu.uploads;
    world.Get<MeshComponent>(id)->castShadows = false;
    ++extraction.frameId;
    CHECK(ctx, resources.Update(device, extraction) == first);
    CHECK_EQ(ctx, bvh.Version(), before + 1u);
    CHECK_EQ(ctx, bvh.GeometryVersion(), geometry);
    CHECK_EQ(ctx, bvh.BlasPoolVersion(), pool);
    CHECK(ctx, bvh.Changes().empty() && bvh.Settled());
    CHECK_EQ(ctx, bvh.WideInstances()[0].flags, mask | collision::kSceneBvhInstanceResting | collision::kSceneBvhInstanceNoShadow);
    CHECK_EQ(ctx, first->gpu.uploads, uploads + 1u);
    CHECK_EQ(ctx, first->gpu.tlasUploads, 1u);
    CHECK_EQ(ctx, first->gpu.blasUploads, 1u);
    ++extraction.frameId;
    CHECK(ctx, resources.Update(device, extraction) == first);
    CHECK_EQ(ctx, first->gpu.uploads, uploads + 1u);
    gi = false;
    ++extraction.frameId;
    CHECK(ctx, !resources.Update(device, extraction));
    CHECK_EQ(ctx, resources.WorldCount(), 0u);
    CHECK(ctx, resources.MaterialIds().empty());
    CHECK(ctx, !first->gpu.instances.IsValid() && !first->gpu.tlasNodes.IsValid() &&
               !first->gpu.blasNodes.IsValid() && !first->gpu.blasTriangles.IsValid());
    resources.Release(device);

    // Independent consumer with the GI add-on registered but switched off.
    // Use real registration, extraction order, frame data and device shutdown.
    auto shared = std::make_shared<sb::SceneBvhResources>();
    FeatureRegistry features;
    ShaderRuntime runtime;
    std::shared_ptr<engine::renderer::addons::surface_cache::SurfaceCacheGpuResources> cache;
    // Register the consumer first. Its declared dependency must order extraction.
    CHECK(ctx, features.AddFeature(engine::renderer::addons::surface_cache::CreateSurfaceCacheFeature(&cache, shared)));
    CHECK(ctx, features.AddFeature(sb::CreateSceneBvhFeature(shared)));
    CHECK(ctx, features.AddFeature(engine::renderer::addons::radiance_cascades::CreateRadianceCascadesFeature(cache, nullptr)));
#ifdef KROM_TESTS_HAVE_DDGI
    CHECK(ctx, features.AddFeature(engine::renderer::addons::ddgi::CreateDdgiFeature(cache)));
    cache->RequestGather("ddgi");
#endif
    CHECK(ctx, features.GetFeatures().front()->GetDependencies() ==
               std::vector<FeatureID>{FeatureID::FromString("krom-scene-bvh")});
    CHECK(ctx, features.InitializeAll(FeatureInitializationContext{device, runtime}));
    CHECK(ctx, cache->SelectedGather() != nullptr);
#ifdef KROM_TESTS_HAVE_DDGI
    CHECK(ctx, cache->SelectedGatherId() == "ddgi");
    CHECK(ctx, !cache->SelectedGather()->IsActive());
    const auto* originalDdgi = cache->SelectedGather();
    CHECK_EQ(ctx, originalDdgi->AuxiliaryCacheRays(), 0u);
    cache->RequestGather("screen_probes_ddgi");
    CHECK(ctx, cache->SelectedGatherId() == "screen_probes_ddgi");
    CHECK(ctx, cache->SelectedGather() && cache->SelectedGather() != originalDdgi);
    CHECK_EQ(ctx, cache->SelectedGather()->AuxiliaryCacheRays(), 21846u);
    CHECK(ctx, !cache->SelectedGather()->IsActive());
    cache->RequestGather("screen_probes");
    CHECK(ctx, !cache->SelectedGather());
    cache->RequestGather("cascades");
    CHECK(ctx, cache->SelectedGatherId() == "cascades");
#endif
    cache->settings.enabled = false;
    shared->RegisterUser(sb::User::Debug, [] { return true; });
    const auto extract = [&] {
        snapshot.Clear();
        for (auto* step : features.GetSceneExtractionSteps())
            step->Extract(extraction);
        return extraction.extractionView.GetFrameData<sb::SceneBvhFrameData>();
    };
    const auto* frame = extract();
    CHECK(ctx, frame && frame->world && frame->world->gpu.instanceCount == 1u);
    CHECK(ctx, cache->worlds.empty() && !cache->programsReady);
    CHECK_EQ(ctx, shared->Requests(), static_cast<uint32_t>(sb::User::Debug));
    shared->UnregisterUser(sb::User::Debug);
    ++extraction.frameId;
    CHECK(ctx, !extract());
    CHECK_EQ(ctx, shared->WorldCount(), 0u);
    shared->RegisterUser(sb::User::Contacts, [] { return true; });
    ++extraction.frameId;
    CHECK(ctx, extract());
    CHECK_EQ(ctx, shared->WorldCount(), 1u);

    // Two outputs of the same ECS world share geometry but never GI state.
    namespace sc = engine::renderer::addons::surface_cache;
    cache->settings.enabled = true;
    cache->supported = true;
    cache->programsReady = true; // extraction only, no compute dispatch on NullDevice
    const auto output = [&](uint32_t target) {
        view.sceneOutputRT.value = target;
        extract();
        const auto* data = extraction.extractionView.GetFrameData<sc::SurfaceCacheFrameData>();
        return data ? *data : sc::SurfaceCacheFrameData{};
    };
    ++extraction.frameId;
    const auto editor = output(11u);
    const auto game = output(22u);
    CHECK(ctx, editor.world && game.world && editor.view && game.view);
    if (editor.world && game.world && editor.view && game.view)
    {
        CHECK(ctx, editor.world != game.world && editor.view != game.view);
        CHECK(ctx, editor.world->scene == game.world->scene);
        game.world->grid.frame = 17u;
        CHECK_EQ(ctx, editor.world->grid.frame, 0u);
        CHECK(ctx, output(22u).world == game.world);
        editor.view->historyValid = game.view->historyValid = true;
        game.world->reuse.stable = 42u;
        sc::RequestSurfaceCacheReset(*cache);
        CHECK(ctx, editor.world->resetRequested && game.world->resetRequested);
        CHECK(ctx, !editor.view->historyValid && !game.view->historyValid);
        CHECK_EQ(ctx, game.world->reuse.stable, 0u);
        editor.world->resetRequested = false;
        CHECK(ctx, game.world->resetRequested);
        ++extraction.frameId;
        output(22u);
        ++extraction.frameId;
        output(11u);
        CHECK(ctx, editor.world->resetRequested);
    }
    features.ShutdownAll(FeatureShutdownContext{});
    CHECK(ctx, !cache->SelectedGather());
    CHECK(ctx, cache->GatherIds().size() == 1u);
    CHECK_EQ(ctx, shared->WorldCount(), 0u);
    device.Shutdown();
}

// Timings for the package notes (meaningful in Release builds).
void TestSceneBvhTimings(test::TestContext& ctx)
{
    const auto blas = BuildShared(MakeSphere(8u, 16u, 0.5f));
    for (const uint32_t count : { 1000u, 10000u })
    {
        std::mt19937 rng(count);
        std::uniform_real_distribution<float> pos(-100.f, 100.f);
        std::uniform_real_distribution<float> angle(0.f, 360.f);
        std::vector<SceneBvhInstanceDesc> descs;
        descs.reserve(count);
        for (uint32_t i = 0u; i < count; ++i)
            descs.push_back(MakeInstance(i + 1u, blas,
                Mat4::TRS(Vec3{ pos(rng), pos(rng) * 0.1f, pos(rng) }, Quat::FromEulerDeg(0.f, angle(rng), 0.f), Vec3{ 1.f, 1.f, 1.f })));

        SceneBvh scene;
        scene.Update(descs);
        const double firstMs = scene.LastUpdate().tlasMs;
        double rebuildMs = 0.0;
        constexpr int kRuns = 5;
        for (int run = 0; run < kRuns; ++run)
        {
            // Move a quarter: forced rebuild.
            for (uint32_t i = 0u; i < count; i += 4u)
            {
                descs[i].objectToWorld.m[3][1] += 0.5f;
                descs[i].transformVersion += 1u;
            }
            scene.Update(descs);
            CHECK(ctx, scene.LastUpdate().kind == SceneBvhUpdateKind::Rebuild);
            rebuildMs += scene.LastUpdate().tlasMs;
        }
        double refitMs = 0.0, refitUpdateMs = 0.0;
        for (int run = 0; run < kRuns; ++run)
        {
            for (uint32_t i = static_cast<uint32_t>(run); i < count; i += 100u)   // 1 %
            {
                descs[i].objectToWorld.m[3][0] += 0.25f;
                descs[i].transformVersion += 1u;
            }
            scene.Update(descs);
            CHECK(ctx, scene.LastUpdate().kind == SceneBvhUpdateKind::Refit);
            refitMs += scene.LastUpdate().tlasMs;
            refitUpdateMs += scene.LastUpdate().ms;
        }
        double idleMs = 0.0;
        for (int run = 0; run < kRuns; ++run)
        {
            scene.Update(descs);
            idleMs += scene.LastUpdate().ms;
        }
        std::fprintf(stdout, "  # test_gi.cpp: TLAS %u instances: first build %.3f ms, rebuild %.3f ms, refit (1 %% moved) %.3f ms "
                             "(whole update %.3f ms), unchanged update %.3f ms, %zu nodes\n",
                     count, firstMs, rebuildMs / kRuns, refitMs / kRuns, refitUpdateMs / kRuns, idleMs / kRuns,
                     scene.TlasNodes().size());
        CHECK_EQ(ctx, scene.TlasNodes().size(), static_cast<size_t>(count) * 2u - 1u);
    }
}

// =============================================================================
// Package 2: trace kernel on the GPU
// =============================================================================

void TestSurfaceCacheShadersCompile(test::TestContext& ctx)
{
    namespace sc = engine::renderer::addons::surface_cache;
    const bool haveDxc = !FindShaderTool(ShaderTool::Dxc).path.empty();
    struct ShaderEntry { const char* name; const char* source; assets::ShaderStage stage; };
    std::vector<ShaderEntry> shaders = {
        { "scene_far_shadow.ps", "#include \"surface_cache_far_shadow.hlsl\"\n", assets::ShaderStage::Fragment },
        { "scene_far_shadow_ms.ps", "#define SC_APPLY_MSAA 1\n#include \"surface_cache_far_shadow.hlsl\"\n", assets::ShaderStage::Fragment },
        { "scene_bvh_skin.cs", renderer::addons::scene_bvh::kSkinnedBvhSkinCs, assets::ShaderStage::Compute },
        { "scene_bvh_refit.cs", renderer::addons::scene_bvh::kSkinnedBvhRefitCs, assets::ShaderStage::Compute },
#ifdef KROM_TESTS_HAVE_DDGI
        { "ddgi_screen_init.cs", "#define DDGI_SCREEN_CACHE 1\n#define DDGI_FORWARD_GRID 1\n#define DDGI_TRACE 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Compute },
        { "ddgi_screen_update.cs", "#define DDGI_SCREEN_CACHE 1\n#define DDGI_FORWARD_GRID 1\n#define DDGI_TRACE 1\n#define DDGI_HISTORY 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Compute },
        { "ddgi_screen.ps", "#define DDGI_SCREEN_CACHE 1\n#define DDGI_FORWARD_GRID 1\n#include \"ddgi_screen.hlsl\"\n", assets::ShaderStage::Fragment },
        { "ddgi_screen_ms.ps", "#define DDGI_SCREEN_CACHE 1\n#define DDGI_FORWARD_GRID 1\n#define SC_APPLY_MSAA 1\n#include \"ddgi_screen.hlsl\"\n", assets::ShaderStage::Fragment },
        { "ddgi_init.cs", "#define DDGI_TRACE 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Compute },
        { "ddgi_update.cs", "#define DDGI_TRACE 1\n#define DDGI_HISTORY 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Compute },
        { "ddgi.ps", "#include \"ddgi.hlsl\"\n", assets::ShaderStage::Fragment },
        { "ddgi_ms.ps", "#define SC_APPLY_MSAA 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Fragment },
        { "ddgi_forward_init.cs", "#define DDGI_FORWARD_GRID 1\n#define DDGI_TRACE 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Compute },
        { "ddgi_forward_update.cs", "#define DDGI_FORWARD_GRID 1\n#define DDGI_TRACE 1\n#define DDGI_HISTORY 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Compute },
        { "ddgi_dense.cs", "#define DDGI_DENSITY 2\n#define DDGI_TRACE 1\n#define DDGI_HISTORY 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Compute },
        { "ddgi_dense.ps", "#define DDGI_DENSITY 2\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Fragment },
        { "ddgi_dense_hybrid.cs", "#define DDGI_DENSITY 2\n#define DDGI_FORWARD_GRID 1\n#define DDGI_HYBRID 1\n#define DDGI_TRACE 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Compute },
        { "ddgi_dense_screen.ps", "#define DDGI_DENSITY 2\n#define DDGI_FORWARD_GRID 1\n#include \"ddgi_screen.hlsl\"\n", assets::ShaderStage::Fragment },
        { "ddgi_forward.ps", "#define DDGI_FORWARD_GRID 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Fragment },
        { "ddgi_forward_ms.ps", "#define DDGI_FORWARD_GRID 1\n#define SC_APPLY_MSAA 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Fragment },
        { "ddgi_hybrid_init.cs", "#define DDGI_FORWARD_GRID 1\n#define DDGI_HYBRID 1\n#define DDGI_TRACE 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Compute },
        { "ddgi_hybrid_update.cs", "#define DDGI_FORWARD_GRID 1\n#define DDGI_HYBRID 1\n#define DDGI_TRACE 1\n#define DDGI_HISTORY 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Compute },
        { "ddgi_hybrid.ps", "#define DDGI_FORWARD_GRID 1\n#define DDGI_HYBRID 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Fragment },
        { "ddgi_hybrid_ms.ps", "#define DDGI_FORWARD_GRID 1\n#define DDGI_HYBRID 1\n#define SC_APPLY_MSAA 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Fragment },
        { "ddgi_hybrid_init_ms.cs", "#define DDGI_FORWARD_GRID 1\n#define DDGI_HYBRID 1\n#define DDGI_TRACE 1\n#define SC_APPLY_MSAA 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Compute },
        { "ddgi_hybrid_update_ms.cs", "#define DDGI_FORWARD_GRID 1\n#define DDGI_HYBRID 1\n#define DDGI_TRACE 1\n#define SC_APPLY_MSAA 1\n#define DDGI_HISTORY 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Compute },
        { "ddgi_hybrid_throttle_update.cs", "#define DDGI_FORWARD_GRID 1\n#define DDGI_HYBRID 1\n#define DDGI_THROTTLE_OFFSCREEN 1\n#define DDGI_TRACE 1\n#define DDGI_HISTORY 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Compute },
        { "ddgi_hybrid_throttle_update_ms.cs", "#define DDGI_FORWARD_GRID 1\n#define DDGI_HYBRID 1\n#define DDGI_THROTTLE_OFFSCREEN 1\n#define DDGI_TRACE 1\n#define SC_APPLY_MSAA 1\n#define DDGI_HISTORY 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Compute },
        { "ddgi_hybrid_edges.ps", "#define DDGI_FORWARD_GRID 1\n#define DDGI_HYBRID 1\n#define DDGI_STABLE_EDGES 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Fragment },
        { "ddgi_hybrid_edges_ms.ps", "#define DDGI_FORWARD_GRID 1\n#define DDGI_HYBRID 1\n#define DDGI_STABLE_EDGES 1\n#define SC_APPLY_MSAA 1\n#include \"ddgi.hlsl\"\n", assets::ShaderStage::Fragment },
#endif
        { "rc_compact_args.cs", "#define RC_ARGS 1\n#define RC_INIT_LIST 1\n#define RC_BATCH_BINS 1\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "rc_compact_trace.cs", "#define RC_TRACE 1\n#define RC_SPARSE_ONLY 1\n#define RC_USE_LIST 1\n#define RC_LOW_STORAGE 1\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "rc_compact_trace_ms.cs", "#define RC_TRACE 1\n#define RC_SPARSE_ONLY 1\n#define RC_USE_LIST 1\n#define RC_LOW_STORAGE 1\n#define SC_APPLY_MSAA 1\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "rc_shared_guide.cs", "#define RC_IRRADIANCE 1\n#define RC_SHARED_GUIDE 1\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "rc_select_wave.cs", "#define KROM_SPIRV_WAVES 1\n#define RC_WAVES 1\n#define RC_EMITTER_SELECT 1\n#define RC_PARALLEL_SELECT 1\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "rc_select64.cs", "#define RC_EMITTER_SELECT 1\n#define RC_PARALLEL_SELECT 1\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "rc_trace32.cs", "#define RC_TRACE 1\n#define RC_TILE_X 8\n#define RC_TILE_Y 4\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "rc_trace128.cs", "#define RC_TRACE 1\n#define RC_TILE_X 8\n#define RC_TILE_Y 16\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "rc_mark128.cs", "#define RC_MARK 1\n#define RC_TILE_X 16\n#define RC_TILE_Y 8\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "rc_args32.cs", "#define RC_ARGS 1\n#define RC_BATCH_BINS 1\n#define RC_BIN_THREADS 32\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "rc_clear128.cs", "#define RC_CLEAR_BINS 1\n#define RC_BIN_THREADS 128\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "rc_accumulate256.cs", "#define RC_ACCUMULATE 1\n#define RC_BATCH_BINS 1\n#define RC_BIN_THREADS 256\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "rc_batch_args.cs", "#define RC_BATCH_BINS 1\n#define RC_ARGS 1\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "rc_batch_clear_bins.cs", "#define RC_BATCH_BINS 1\n#define RC_CLEAR_BINS 1\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "rc_batch_accumulate.cs", "#define RC_BATCH_BINS 1\n#define RC_ACCUMULATE 1\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Compute },
        { "probe_sobol.ps", "#define SC_PROBE_SOBOL 1\n#define SC_GATHER_RAYS 1\n#include \"surface_cache_gather.hlsl\"\n", assets::ShaderStage::Fragment },
        { "diffuse_filter.ps", "#define SC_DIFFUSE_FILTER 1\n#define SC_GATHER_FILTER 1\n#include \"surface_cache_gather.hlsl\"\n", assets::ShaderStage::Fragment },
        { "group_cell_rays.cs", "#define SC_KERNEL_TRACE 1\n#define SC_GROUP_CELL_RAYS 1\n#include \"surface_cache_update.hlsl\"\n", assets::ShaderStage::Compute },
        { "blocker.cs", "#define SC_MOVING_SHADOWS 1\n#define SC_KERNEL_RESOLVE 1\n#include \"surface_cache_update.hlsl\"\n", assets::ShaderStage::Compute },
        { "surface_cache_trace.cs", sc::kTraceCsHlsl, assets::ShaderStage::Compute },
        { "surface_cache_overlay.ps", sc::kOverlayPsHlsl, assets::ShaderStage::Fragment },
        { "surface_cache_fullscreen.vs", sc::kFullscreenVsHlsl, assets::ShaderStage::Vertex },
        { "surface_cache_apply.ps", sc::kApplyPsHlsl[0], assets::ShaderStage::Fragment },
        { "surface_cache_apply_ms.ps", sc::kApplyPsHlsl[1], assets::ShaderStage::Fragment },
    };
    for (uint32_t i = 0u; i < sc::SurfaceCacheGpuResources::kCacheKernelCount; ++i)
        shaders.push_back({ sc::kCacheKernelNames[i], sc::kCacheKernelHlsl[i], assets::ShaderStage::Compute });
    // Final gather (package 5, screen probes): every pass, plain and MSAA depth.
    for (uint32_t i = 0u; i < sc::SurfaceCacheGpuResources::kGatherPassCount * 2u; ++i)
        shaders.push_back({ sc::kGatherNames[i], sc::kGatherPsHlsl[i], assets::ShaderStage::Fragment });
    for (uint32_t i = 0u; i < 2u; ++i)
    {
        shaders.push_back({ sc::kGatherGenerateNames[i], sc::kGatherGenerateHlsl[i], assets::ShaderStage::Compute });
        shaders.push_back({ sc::kGatherPlaceNames[i], sc::kGatherPlaceHlsl[i], assets::ShaderStage::Compute });
    }
    // Radiance cascades (experiment, addons/radiance_cascades).
    namespace rc = engine::renderer::addons::radiance_cascades;
    for (uint32_t i = 0u; i < rc::RadianceCascadesResources::kKernelCount; ++i)
        shaders.push_back({ rc::kRadianceCascadesKernelNames[i], rc::kRadianceCascadesKernelHlsl[i], assets::ShaderStage::Compute });
    for (uint32_t i = 0u; i < rc::RadianceCascadesResources::kOutputCount; ++i)
        shaders.push_back({ rc::kRadianceCascadesOutputNames[i], rc::kRadianceCascadesOutputHlsl[i], assets::ShaderStage::Fragment });
    shaders.push_back({ "rc_edges.ps", "#define RC_UPSAMPLE 1\n#define RC_EDGE_ROWS 1\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Fragment });
    shaders.push_back({ "rc_edges_ms.ps", "#define RC_UPSAMPLE 1\n#define RC_EDGE_ROWS 1\n#define SC_APPLY_MSAA 1\n#include \"radiance_cascades.hlsl\"\n", assets::ShaderStage::Fragment });
    // Contact shadows (addons/contact_shadow): screen space and with the scene BVH ray.
    namespace cs = engine::renderer::addons::contact_shadow;
    static const std::string contactTrace[4] = { cs::ContactShadowTraceSource(false, false), cs::ContactShadowTraceSource(false, true),
                                                 cs::ContactShadowTraceSource(true, false), cs::ContactShadowTraceSource(true, true) };
    static const char* const contactNames[4] = { "contact_shadow_trace.ps", "contact_shadow_trace_ms.ps",
                                                 "contact_shadow_trace_bvh.ps", "contact_shadow_trace_bvh_ms.ps" };
    for (uint32_t i = 0u; i < 4u; ++i)
        shaders.push_back({ contactNames[i], contactTrace[i].c_str(), assets::ShaderStage::Fragment });
    shaders.push_back({ "contact_shadow_fullscreen.vs", cs::ContactShadowFullscreenVsSource(), assets::ShaderStage::Vertex });
    shaders.push_back({ "contact_shadow_blur.ps", cs::ContactShadowBlurSource(), assets::ShaderStage::Fragment });
    for (const auto& entry : shaders)
    {
        assets::ShaderAsset shader{};
        shader.debugName = entry.name;
        shader.stage = entry.stage;
        shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        shader.entryPoint = "main";
        shader.sourceCode = entry.source;
        for (const auto target : test::kShaderTargets)
        {
            if (shader.debugName == "rc_select_wave.cs" && target != assets::ShaderTargetProfile::Vulkan_SPIRV)
                continue;
            if (target == assets::ShaderTargetProfile::Vulkan_SPIRV && !haveDxc)
            {
                std::fprintf(stdout, "  # test_gi.cpp: dxc.exe not found, Vulkan compile of %s skipped\n", entry.name);
                continue;
            }
            assets::CompiledShaderArtifact artifact{};
            std::string error;
            const bool ok = ShaderCompiler::CompileForTarget(shader, target, artifact, &error);
            if (!ok)
                std::fprintf(stderr, "test_gi.cpp: %s (%s): %s\n", entry.name, ShaderCompiler::ToString(target), error.c_str());
            CHECK(ctx, ok);
            CHECK(ctx, !artifact.bytecode.empty());
        }
    }
}

// Radiance cascades: the sizes of the add-on are those of its shader, and the GPU
// memory stays within what a 6 GB card can spare.
void TestRadianceCascadesSizes(test::TestContext& ctx)
{
    namespace rc = engine::renderer::addons::radiance_cascades;
    using Res = rc::RadianceCascadesResources;
    std::ifstream in(PathFromUtf8(KROM_SOURCE_DIR) / "shaders" / "radiance_cascades.hlsl", std::ios::binary);
    const std::string source((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(ctx, !source.empty());
    const std::string pool = "RC_POOL[4] = { " + std::to_string(Res::kPool[0]) + "u, " + std::to_string(Res::kPool[1]) + "u, " +
                             std::to_string(Res::kPool[2]) + "u, " + std::to_string(Res::kPool[3]) + "u }";
    CHECK(ctx, source.find(pool) != std::string::npos);
    CHECK(ctx, source.find("RC_SLOTS = " + std::to_string(Res::kSlots) + "u;") != std::string::npos);
    uint32_t bins = 0u;
    for (uint32_t c = 0u; c < Res::kCascades; ++c)
        bins += Res::kPool[c] * Res::Directions(c);
    CHECK_EQ(ctx, bins, Res::kBins);
    // A TLAS of a few resting instances still names instances of the whole table.
    CHECK_EQ(ctx, rc::RadianceCascadesEmitterIndexLevels(4u), 1u);
    CHECK_EQ(ctx, rc::RadianceCascadesEmitterIndexLevels(4u, 256u), 1u);
    CHECK_EQ(ctx, rc::RadianceCascadesEmitterIndexLevels(4u, 257u), 2u);
    // Fused RC_MERGE must read exactly the same four packed directions,
    // in the same order as the separate RC_REDUCE pass.
    for (uint32_t c = 1u; c + 1u < Res::kCascades; ++c)
    {
        const uint32_t width = 16u << c;
        bool identical = true;
        for (uint32_t d = 0; d < Res::Directions(c - 1u); ++d)
        {
            const uint32_t thread = d % 32u;
            const uint32_t first = 2u * thread + thread / (width / 2u) * width;
            const uint32_t x = d % (width / 2u), y = d / (width / 2u);
            for (uint32_t k = 0; k < 4u; ++k)
            {
                const uint32_t local = first + (k & 1u) + (k >> 1u) * width;
                const uint32_t reference = (2u * y + (k >> 1u)) * width + 2u * x + (k & 1u);
                identical &= local < 128u && (d / 32u) * 128u + local == reference;
            }
        }
        CHECK(ctx, identical);
    }
    CHECK(ctx, source.find("RC_DEPTH_BINS = " + std::to_string(Res::kDepthBins) + "u;") != std::string::npos);
    CHECK(ctx, source.find("RC_IRR = RC_NEE_LIST + 3u * RC_NEE_SAMPLES * 4096u;") != std::string::npos);
    // The adaptive hemisphere needs the records of RC_TRACE.
    CHECK(ctx, source.find("size.x * size.y <= (RC_PROBE_SUMS - RC_BINS) / RC_RECORD_WORDS") != std::string::npos);
    CHECK(ctx, source.find("RC_RECORD_WORDS = 12u;") != std::string::npos);
    CHECK(ctx, source.find("RC_PROBE_SUMS = 4u * RC_BINS + 2u * RC_DEPTH_BINS;") != std::string::npos);
    CHECK(ctx, source.find("RC_RAY_GUIDE = RC_GUIDE + 4u * 4096u;") != std::string::npos);
    CHECK(ctx, Res::RecordsFit(1280u, 720u));     // 2560 x 1440
    CHECK(ctx, !Res::RecordsFit(1920u, 1080u));   // 3840 x 2160
    constexpr uint32_t maxList = (3u * Res::kBins + 2u * Res::kDepthBins - 1u) / 13u;
    CHECK(ctx, Res::ListFits(maxList, 1u) && !Res::ListFits(maxList + 1u, 1u));
    CHECK(ctx, Res::ListFits(1280u, 720u) && !Res::ListFits(1920u, 1080u));
    CHECK(ctx, !Res::ListFits(0xffffffffu, 0xffffffffu));
    CHECK(ctx, (maxList + 31u) / 32u <= 65535u);
    CHECK(ctx, !rc::RadianceCascadesSettings{}.adaptiveHemisphere);
    CHECK(ctx, rc::RadianceCascadesMemory(1u) < 175ull * 1048576ull);
    CHECK(ctx, rc::RadianceCascadesMemory(2u) < 260ull * 1048576ull);
}

// The trace kernel of shaders/scene_bvh_trace.hlsl on WARP, against
// SceneBvh::TraceClosest/TraceAny (package 1, the CPU reference).
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
struct WarpTraceRay { float o[3]; float tMax; float d[3]; uint32_t pad; };

// Runs TraceClosest and TraceAny of shaders/scene_bvh_trace.hlsl on WARP
// for each ray over the given wide BVH. out4 per ray: closest t (bits, or
// 0xFFFFFFFF), entity of the hit instance, any (0/1), stack overflows.
bool RunWarpTrace(test::TestContext& ctx, const std::vector<collision::Bvh4Node>& tlas,
                  const std::vector<collision::Bvh4Node>& blas, const std::vector<collision::BvhTriangle>& triangles,
                  const std::vector<collision::GpuBvhInstance>& instances, const std::vector<WarpTraceRay>& rays,
                  std::vector<uint32_t>& out4, int query = 0,   // 0 visibility, 1 shadow, 2 contact
                  const collision::BvhAlphaContext* alpha = nullptr, uint32_t alphaUvCount = 0u)
{
    using GpuRay = WarpTraceRay;
    const uint32_t rayCount = static_cast<uint32_t>(rays.size());
    static const char* const kTestCs = R"(#include "scene_bvh_trace.hlsl"
struct TestRay { float3 o; float tMax; float3 d; uint pad; };
StructuredBuffer<TestRay> gRays : register(t5);
cbuffer TestParams : register(b0) { uint gRayCount; uint gTlasNodeCount; uint2 gPad; };
RWStructuredBuffer<uint4> gOut : register(u0);
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= gRayCount)
        return;
    const TestRay r = gRays[id.x];
    TraceStats s = TraceStatsZero();
#ifdef TEST_SHADOWS
    float distanceToHit;
#ifdef TEST_CONTACT
    const bool closest = TraceContactClosest(r.o, r.d, 0.0f, r.tMax, gTlasNodeCount, distanceToHit, s);
    // Soft ray-traced shadows: the same distance.
    float nearestDistance;
    const bool nearest = TraceShadowBothFaces(r.o, r.d, 0.0f, r.tMax, gTlasNodeCount, true, nearestDistance, s);
    const bool sameHit = nearest == closest && nearestDistance == distanceToHit;
    // The first hit may lie behind the nearest: told apart from it in bit 1 of z.
    float firstDistance;
    const bool first = TraceShadowBothFaces(r.o, r.d, 0.0f, r.tMax, gTlasNodeCount, false, firstDistance, s);
    const uint behind = first && firstDistance > nearestDistance ? 2u : 0u;
#else
    const bool sameHit = true;
    const uint behind = 0u;
    const bool closest = TraceShadowClosest(r.o, r.d, 0.0f, r.tMax, gTlasNodeCount, distanceToHit, s);
#endif
    const bool any = TraceShadow(r.o, r.d, 0.0f, r.tMax, gTlasNodeCount, s);
    gOut[id.x] = uint4(closest ? asuint(distanceToHit) : 0xFFFFFFFFu, sameHit ? 0u : 1u, (any ? 1u : 0u) | behind, s.overflows);
#else
    TraceHit h;
    const bool closest = TraceClosest(r.o, r.d, 0.0f, r.tMax, gTlasNodeCount, h, s);
    const bool any = TraceAny(r.o, r.d, 0.0f, r.tMax, gTlasNodeCount, s);
    gOut[id.x] = uint4(closest ? asuint(h.t) : 0xFFFFFFFFu,
                       closest ? gInstances[h.instance].entity : 0xFFFFFFFFu,
                       any ? 1u : 0u, s.overflows);
#endif
}
)";
    assets::ShaderAsset cs{};
    cs.debugName = "GiTraceWarpCS";
    cs.stage = assets::ShaderStage::Compute;
    cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    cs.entryPoint = "main";
    cs.sourceCode = std::string(query >= 1 ? "#define TEST_SHADOWS 1\n" : "") + (query == 2 ? "#define TEST_CONTACT 1\n" : "") + kTestCs;
    assets::CompiledShaderArtifact compiled{};
    std::string error;
    const bool compiledOk = ShaderCompiler::CompileForTarget(cs, assets::ShaderTargetProfile::DirectX11_SM5, compiled, &error);
    if (!compiledOk)
        std::fprintf(stderr, "test_gi.cpp: trace test shader: %s\n", error.c_str());
    CHECK(ctx, compiledOk);
    if (!compiledOk)
        return false;

    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> command;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                   D3D11_SDK_VERSION, &device, nullptr, &command);
    CHECK(ctx, SUCCEEDED(hr));
    if (FAILED(hr))
        return false;
    ComPtr<ID3D11ComputeShader> shader;
    CHECK(ctx, SUCCEEDED(device->CreateComputeShader(compiled.bytecode.data(), compiled.bytecode.size(), nullptr, &shader)));

    const auto makeSrv = [&](const void* data, uint32_t count, uint32_t stride, ComPtr<ID3D11Buffer>& buffer,
                             ComPtr<ID3D11ShaderResourceView>& srv)
    {
        count = std::max(count, 1u);
        std::vector<uint8_t> zero(static_cast<size_t>(count) * stride, 0u);
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = count * stride;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = stride;
        D3D11_SUBRESOURCE_DATA init{ data ? data : zero.data(), 0u, 0u };
        bool ok = SUCCEEDED(device->CreateBuffer(&desc, &init, &buffer));
        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = DXGI_FORMAT_UNKNOWN;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        srvDesc.Buffer.NumElements = count;
        ok = ok && SUCCEEDED(device->CreateShaderResourceView(buffer.Get(), &srvDesc, &srv));
        return ok;
    };
    ComPtr<ID3D11Buffer> b[5];
    ComPtr<ID3D11ShaderResourceView> srv[5];
    // The GPU traverses the wide form (collision/WideBvh.hpp), as the add-on uploads it.
    bool ok = makeSrv(tlas.data(), static_cast<uint32_t>(tlas.size()), sizeof(collision::Bvh4Node), b[0], srv[0]) &&
              makeSrv(blas.data(), static_cast<uint32_t>(blas.size()), sizeof(collision::Bvh4Node), b[1], srv[1]) &&
              makeSrv(triangles.data(), static_cast<uint32_t>(triangles.size()), sizeof(collision::BvhTriangle), b[2], srv[2]) &&
              makeSrv(instances.data(), static_cast<uint32_t>(instances.size()), sizeof(collision::GpuBvhInstance), b[3], srv[3]) &&
              makeSrv(rays.data(), rayCount, sizeof(GpuRay), b[4], srv[4]);
    CHECK(ctx, ok);
    if (!ok)
        return false;

    D3D11_BUFFER_DESC outDesc{};
    outDesc.ByteWidth = rayCount * 16u;
    outDesc.Usage = D3D11_USAGE_DEFAULT;
    outDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    outDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    outDesc.StructureByteStride = 16u;
    D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
    uavDesc.Format = DXGI_FORMAT_UNKNOWN;
    uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uavDesc.Buffer.NumElements = rayCount;
    D3D11_BUFFER_DESC stagingDesc{};
    stagingDesc.ByteWidth = rayCount * 16u;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    const uint32_t paramsData[4] = { rayCount, static_cast<uint32_t>(tlas.size()), 0u, 0u };
    D3D11_BUFFER_DESC paramsDesc{};
    paramsDesc.ByteWidth = sizeof(paramsData);
    paramsDesc.Usage = D3D11_USAGE_DEFAULT;
    paramsDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA paramsInit{ paramsData, 0u, 0u };
    ComPtr<ID3D11Buffer> out, staging, params;
    ComPtr<ID3D11UnorderedAccessView> uav;
    ok = SUCCEEDED(device->CreateBuffer(&outDesc, nullptr, &out)) &&
         SUCCEEDED(device->CreateUnorderedAccessView(out.Get(), &uavDesc, &uav)) &&
         SUCCEEDED(device->CreateBuffer(&stagingDesc, nullptr, &staging)) &&
         SUCCEEDED(device->CreateBuffer(&paramsDesc, &paramsInit, &params));
    CHECK(ctx, ok);
    if (!ok)
        return false;

    ID3D11ShaderResourceView* views[6] = { srv[0].Get(), srv[1].Get(), srv[2].Get(), srv[3].Get(), nullptr, srv[4].Get() };
    ID3D11UnorderedAccessView* uavs[1] = { uav.Get() };
    ID3D11Buffer* cbs[1] = { params.Get() };
    command->CSSetShader(shader.Get(), nullptr, 0u);
    command->CSSetShaderResources(0u, 6u, views);
    command->CSSetUnorderedAccessViews(0u, 1u, uavs, nullptr);
    command->CSSetConstantBuffers(0u, 1u, cbs);
    ComPtr<ID3D11Buffer> uvBuffer;
    ComPtr<ID3D11Texture2D> layers;
    ComPtr<ID3D11ShaderResourceView> alphaSrv[2];
    if (alpha)
    {
        D3D11_TEXTURE2D_DESC texDesc{};
        texDesc.Width = texDesc.Height = alpha->layerSize;
        texDesc.MipLevels = 1u;
        texDesc.ArraySize = alpha->layerCount;
        texDesc.Format = DXGI_FORMAT_R8_UNORM;
        texDesc.SampleDesc.Count = 1u;
        texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        std::vector<D3D11_SUBRESOURCE_DATA> init(alpha->layerCount);
        for (uint32_t i = 0u; i < alpha->layerCount; ++i)
            init[i] = { alpha->layers + size_t(i) * alpha->layerSize * alpha->layerSize, alpha->layerSize, 0u };
        D3D11_SHADER_RESOURCE_VIEW_DESC arrayDesc{};
        arrayDesc.Format = DXGI_FORMAT_R8_UNORM;
        arrayDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        arrayDesc.Texture2DArray.MipLevels = 1u;
        arrayDesc.Texture2DArray.ArraySize = alpha->layerCount;
        ok = SUCCEEDED(device->CreateTexture2D(&texDesc, init.data(), &layers)) &&
             SUCCEEDED(device->CreateShaderResourceView(layers.Get(), &arrayDesc, &alphaSrv[0])) &&
             makeSrv(alpha->uvs, alphaUvCount, sizeof(collision::BvhTriangleUv), uvBuffer, alphaSrv[1]);
        CHECK(ctx, ok);
        ID3D11ShaderResourceView* alphaViews[2] = { alphaSrv[0].Get(), alphaSrv[1].Get() };
        command->CSSetShaderResources(engine::renderer::bindings::scene_bvh::kOpacityTexture, 2u, alphaViews);
    }
    command->Dispatch((rayCount + 63u) / 64u, 1u, 1u);
    command->CopyResource(staging.Get(), out.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    CHECK(ctx, SUCCEEDED(command->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)));
    if (!mapped.pData)
        return false;
    const uint32_t* result = static_cast<const uint32_t*>(mapped.pData);
    out4.assign(result, result + static_cast<size_t>(rayCount) * 4u);
    command->Unmap(staging.Get(), 0u);
    return true;
}
#endif

// Alpha test of the rays: the CPU traversals (binary and wide) against brute
// force with the opacity worked out independently, the kernel on WARP against
// the CPU; holes, two cutoffs on one BLAS, box projection, cut-away materials.
void TestSceneBvhAlphaTest(test::TestContext& ctx)
{
    using namespace collision;
    // Two opacity layers: a checkerboard of 4x4 fields and a ramp along x.
    constexpr uint32_t kSize = 64u;
    std::vector<uint8_t> layers(2u * kSize * kSize);
    for (uint32_t y = 0u; y < kSize; ++y)
        for (uint32_t x = 0u; x < kSize; ++x)
        {
            layers[y * kSize + x] = ((x / 16u + y / 16u) & 1u) ? 255u : 0u;
            layers[kSize * kSize + y * kSize + x] = static_cast<uint8_t>(x * 4u);
        }

    // A grid of quads in the xy plane, [-1, 1], uv 0..1 across it; the triangle
    // order of the BLAS differs from the index order.
    assets::SubMeshData grid{};
    constexpr uint32_t kCells = 6u;
    for (uint32_t y = 0u; y <= kCells; ++y)
        for (uint32_t x = 0u; x <= kCells; ++x)
        {
            const float u = float(x) / kCells, v = float(y) / kCells;
            grid.positions.insert(grid.positions.end(), { u * 2.f - 1.f, v * 2.f - 1.f, 0.f });
            grid.uvs.insert(grid.uvs.end(), { u, v });
        }
    for (uint32_t y = 0u; y < kCells; ++y)
        for (uint32_t x = 0u; x < kCells; ++x)
        {
            const uint32_t a = y * (kCells + 1u) + x, b = a + kCells + 1u;
            grid.indices.insert(grid.indices.end(), { a, a + 1u, b, a + 1u, b + 1u, b });
        }
    auto blas = std::make_shared<MeshBvh>();
    CHECK(ctx, blas->Build(grid.positions, grid.indices));
    auto uvs = std::make_shared<std::vector<BvhTriangleUv>>(blas->Triangles().size());
    for (size_t i = 0u; i < uvs->size(); ++i)
        for (uint32_t k = 0u; k < 3u; ++k)
        {
            float* out = k == 0u ? (*uvs)[i].uv0 : k == 1u ? (*uvs)[i].uv1 : (*uvs)[i].uv2;
            const uint32_t vertex = grid.indices[size_t(blas->Triangles()[i].primitive) * 3u + k];
            out[0] = grid.uvs[vertex * 2u];
            out[1] = grid.uvs[vertex * 2u + 1u];
        }

    const auto place = [&](uint64_t key, float z, const SceneBvhAlpha& alpha, float scale = 1.f) {
        math::Mat4 m = math::Mat4::Identity();
        m.m[0][0] = scale;
        m.m[1][1] = scale;
        m.m[3][2] = z;
        SceneBvhInstanceDesc d = MakeInstance(key, blas, m);
        d.entity = static_cast<uint32_t>(key);
        d.alpha = alpha;
        d.alphaUvs = uvs;
        return d;
    };
    SceneBvhAlpha checker{};
    checker.mode = SceneBvhAlphaMode::MeshUv;
    checker.threshold = 0.5f;
    checker.uvScale[0] = 1.5f;
    checker.uvOffset[1] = 0.25f;
    SceneBvhAlpha rampLow{}, rampHigh{};
    rampLow.mode = rampHigh.mode = SceneBvhAlphaMode::MeshUv;
    rampLow.layer = rampHigh.layer = 1u;
    rampLow.threshold = 0.25f;
    rampHigh.threshold = 0.75f;
    SceneBvhAlpha box{};
    box.mode = SceneBvhAlphaMode::BoxUv;
    box.threshold = 0.5f;
    box.boxTileSize = 0.7f;
    SceneBvhAlpha invisible{};
    invisible.mode = SceneBvhAlphaMode::Invisible;
    // The same BLAS six times behind each other, an opaque wall last.
    std::vector<SceneBvhInstanceDesc> descs{
        place(1u, 0.f, invisible), place(2u, 1.f, checker), place(3u, 2.f, rampHigh),
        place(4u, 3.f, rampLow), place(5u, 4.f, box, 1.7f), place(6u, 5.f, SceneBvhAlpha{}) };
    SceneBvh scene;
    scene.Update(descs);
    CHECK_EQ(ctx, scene.AlphaUvs().size(), uvs->size());   // once for all instances of the BLAS
    BvhAlphaContext alpha{ scene.AlphaUvs().data(), layers.data(), kSize, 2u };

    // Opacity worked out from the world position, without the BVH's data.
    const auto texel = [&](uint32_t layer, float u, float v) {
        const float x = (u - std::floor(u)) * kSize - 0.5f, y = (v - std::floor(v)) * kSize - 0.5f;
        const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
        const auto at = [&](int cx, int cy) {
            return layers[(size_t(layer) * kSize + size_t((cy + int(kSize)) % int(kSize))) * kSize + size_t((cx + int(kSize)) % int(kSize))] / 255.f;
        };
        const float fx = x - float(x0), fy = y - float(y0);
        return (at(x0, y0) * (1.f - fx) + at(x0 + 1, y0) * fx) * (1.f - fy) + (at(x0, y0 + 1) * (1.f - fx) + at(x0 + 1, y0 + 1) * fx) * fy;
    };
    // Entity of the first surface that counts, 0 for none. unsure: too close to a threshold to judge.
    const auto expected = [&](const Vec3& o, const Vec3& d, bool& unsure) {
        unsure = false;
        for (uint32_t i = 1u; i < 6u; ++i)
        {
            const float t = (float(i) - o.z) / d.z;
            const float scale = i == 4u ? 1.7f : 1.f;
            const float x = o.x + d.x * t, y = o.y + d.y * t;
            unsure |= std::fabs(std::fabs(x) - scale) < 1e-3f || std::fabs(std::fabs(y) - scale) < 1e-3f;
            if (t < 0.f || std::fabs(x) > scale || std::fabs(y) > scale)
                continue;
            const float u = x * 0.5f + 0.5f, v = y * 0.5f + 0.5f;
            float opacity = 1.f, threshold = 0.5f;
            if (i == 1u) opacity = texel(0u, u * 1.5f, v + 0.25f);
            if (i == 2u) { opacity = texel(1u, u, v); threshold = 0.75f; }
            if (i == 3u) { opacity = texel(1u, u, v); threshold = 0.25f; }
            if (i == 4u) opacity = texel(0u, x / 0.7f, y / 0.7f);
            unsure |= std::fabs(opacity - threshold) < 2e-3f;
            if (opacity >= threshold)
                return i + 1u;
        }
        return 0u;
    };

    std::mt19937 rng(17u);
    std::uniform_real_distribution<float> spread(-1.1f, 1.1f);
    const auto& tlas = scene.WideTlasNodes();
    const auto& wideBlas = scene.WideBlasNodes();
    const auto& instances = scene.WideInstances();
    const auto& tris = scene.BlasTriangles();
    const uint32_t nodes = static_cast<uint32_t>(tlas.size());
    std::vector<uint32_t> cpuEntity;
    std::vector<Vec3> origins, directions;
    std::vector<uint8_t> skip;
    uint32_t seen[7] = {};
    for (uint32_t i = 0u; i < 3000u; ++i)
    {
        const Vec3 o{ spread(rng), spread(rng), -1.f };
        const Vec3 target{ spread(rng), spread(rng), 5.f };
        const Vec3 d = (target - o).Normalized();
        bool unsure = false;
        const uint32_t want = expected(o, d, unsure);
        SceneRayHit hit{};
        const bool found = scene.TraceClosest(o, d, 0.f, 100.f, hit, nullptr, &alpha);
        WideBvhHit wide{};
        const bool wideFound = WideBvhTraceClosest(tlas.data(), nodes, wideBlas.data(), tris.data(), instances.data(),
                                                   o, d, 0.f, 100.f, wide, nullptr, &alpha);
        CHECK_EQ(ctx, found, wideFound);
        if (found && wideFound)
            CHECK_EQ(ctx, instances[wide.instance].entity, hit.entity);
        const uint32_t got = found ? hit.entity : 0u;
        if (!unsure)
            CHECK_EQ(ctx, got, want);
        ++seen[got];
        CHECK_EQ(ctx, scene.TraceAny(o, d, 0.f, 100.f, nullptr, &alpha), found);
        CHECK_EQ(ctx, WideBvhTraceAny(tlas.data(), nodes, wideBlas.data(), tris.data(), instances.data(), o, d, 0.f,
                                      100.f, nullptr, &alpha), found);
        CHECK_EQ(ctx, WideBvhTraceShadowBothFaces(tlas.data(), nodes, wideBlas.data(), tris.data(), instances.data(),
                                                  o, d, 0.f, 100.f, nullptr, &alpha), found);
        origins.push_back(o);
        directions.push_back(d);
        cpuEntity.push_back(got);
        skip.push_back(unsure ? 1u : 0u);
        // Without the context every hit counts: the first surface, also the cut-away one.
        SceneRayHit plain{};
        if (std::fabs(o.x) < 0.5f && std::fabs(o.y) < 0.5f && std::fabs(target.x) < 0.5f && std::fabs(target.y) < 0.5f)
            CHECK(ctx, scene.TraceClosest(o, d, 0.f, 100.f, plain) && plain.entity == 1u);
    }
    CHECK_EQ(ctx, seen[1], 0u);
    for (uint32_t i = 2u; i <= 6u; ++i)
        CHECK(ctx, seen[i] > 50u);

#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    std::vector<WarpTraceRay> rays;
    for (size_t i = 0u; i < origins.size(); ++i)
        rays.push_back({ { origins[i].x, origins[i].y, origins[i].z }, 100.f,
                         { directions[i].x, directions[i].y, directions[i].z }, 0u });
    for (int query = 0; query < 3; ++query)
    {
        std::vector<uint32_t> out4;
        if (!RunWarpTrace(ctx, tlas, wideBlas, tris, instances, rays, out4, query, &alpha,
                          static_cast<uint32_t>(scene.AlphaUvs().size())))
            continue;
        uint32_t wrong = 0u;
        for (size_t i = 0u; i < rays.size(); ++i)
        {
            if (skip[i])
                continue;
            if (query == 0)
                wrong += (out4[i * 4u] != 0xFFFFFFFFu ? out4[i * 4u + 1u] : 0u) != cpuEntity[i] ? 1u : 0u;
            if (query != 1)   // shadow queries see one side only
                wrong += (out4[i * 4u] != 0xFFFFFFFFu) != (cpuEntity[i] != 0u) ? 1u : 0u;
            if (query != 0)
                wrong += out4[i * 4u + 1u];   // TraceShadowBothFaces(nearest) differs from TraceContactClosest
            if (query == 2 && cpuEntity[i] != 0u && out4[i * 4u] != 0xFFFFFFFFu)
            {
                // Independent of any traversal: the instance of entity n lies in the plane z = n - 1.
                float distance = 0.f;
                std::memcpy(&distance, &out4[i * 4u], sizeof(distance));
                const float want = (float(cpuEntity[i] - 1u) - origins[i].z) / directions[i].z;
                wrong += std::fabs(distance - want) > 1e-3f ? 1u : 0u;
            }
        }
        CHECK_EQ(ctx, wrong, 0u);
    }
#endif

    // Changes: other holes in place are reported, the geometry stays; the same again is nothing.
    const uint64_t geometry = scene.GeometryVersion(), pool = scene.BlasPoolVersion(), uvVersion = scene.AlphaUvVersion();
    uint64_t version = scene.Version();
    engine::renderer::addons::surface_cache::SurfaceCacheValidation validation;
    validation.Capture(scene);
    CHECK(ctx, validation.Matches(scene));
    descs[1].alpha.threshold = 0.6f;
    scene.Update(descs);
    CHECK_EQ(ctx, scene.Changes().size(), 1u);
    CHECK(ctx, !scene.Changes().empty() && scene.Changes()[0].kind == SceneBvhChangeKind::Appearance &&
               scene.Changes()[0].entity == 2u);
    CHECK(ctx, !validation.Matches(scene));
    CHECK(ctx, scene.Version() > version && scene.GeometryVersion() == geometry && scene.BlasPoolVersion() == pool &&
               scene.AlphaUvVersion() == uvVersion);
    version = scene.Version();
    scene.Update(descs);
    CHECK(ctx, scene.Changes().empty() && scene.Version() == version);
    validation.Capture(scene);
    // Nobody needs the coordinates any more.
    for (auto& d : descs)
        d.alpha = SceneBvhAlpha{};
    scene.Update(descs);
    CHECK(ctx, scene.AlphaUvs().empty() && scene.AlphaUvVersion() > uvVersion);
    CHECK(ctx, !validation.Matches(scene));
    // Coordinates that do not fit the BLAS: opaque instead of a read past them.
    descs[1].alpha = checker;
    descs[1].alphaUvs = std::make_shared<std::vector<BvhTriangleUv>>(3u);
    scene.Update(descs);
    CHECK_EQ(ctx, (scene.Instances()[1].flags >> kSceneBvhAlphaModeShift) & 3u, 0u);
}

// The opacity layers: which materials get one, the values the traversal tests
// with, changes, sharing, release.
void TestAlphaMaterials(test::TestContext& ctx)
{
    static uint32_t graphWarnings = 0u;
    graphWarnings = 0u;
    Debug::SetLogObserver([](LogLevel level, const char* message) {
        if (level == LogLevel::Warning && std::strstr(message, "'GraphWorld'"))
            ++graphWarnings;
    });
    const LogLevel oldLevel = Debug::MinLevel;
    Debug::MinLevel = LogLevel::Warning;
    namespace sb = engine::renderer::addons::scene_bvh;
    null_backend::NullDevice device;
    CHECK(ctx, device.Initialize({}));
    assets::AssetRegistry registry;
    const auto addTexture = [&](const char* name, uint32_t gpu, assets::TextureFormat format, auto alphaAt) {
        auto asset = std::make_unique<assets::TextureAsset>();
        asset->state = assets::AssetState::Loaded;
        asset->width = asset->height = 8u;
        asset->format = format;
        for (uint32_t i = 0u; i < 64u; ++i)
            asset->pixelData.insert(asset->pixelData.end(), { 10, 20, 30, static_cast<uint8_t>(alphaAt(i % 8u)) });
        registry.SetGpuTextureAsset(TextureHandle::Make(gpu, 1u), registry.textures.Add(std::move(asset)));
        return TextureHandle::Make(gpu, 1u);
    };
    const auto halves = [](uint32_t x) { return x < 4u ? 0u : 200u; };
    const TextureHandle cut = addTexture("cut", 501u, assets::TextureFormat::RGBA8_UNORM, halves);
    const TextureHandle full = addTexture("full", 502u, assets::TextureFormat::RGBA8_SRGB, [](uint32_t) { return 255u; });
    const TextureHandle packed = addTexture("packed", 503u, assets::TextureFormat::BC3, halves);
    const auto addShader = [&](const char* path) {
        auto asset = std::make_unique<assets::ShaderAsset>();
        asset->debugName = path;
        return registry.GetOrAddShader(path, std::move(asset));
    };
    const ShaderHandle pbrShadow = addShader("shaders/shadow_pbr.ps.hlsl");
    const ShaderHandle litShadow = addShader("shaders/shadow.ps.hlsl");
    const ShaderHandle unlitShadow = addShader("shaders/quad_unlit.ps.hlsl");
    const ShaderHandle ownShadow = addShader("game/leaf_shadow.ps.hlsl");

    MaterialSystem materials;
    const auto param = [](const char* name, MaterialParam::Type type, float a, float b = 0.f, float c = 0.f, float d = 0.f) {
        MaterialParam p{};
        p.name = name;
        p.type = type;
        p.value.f[0] = a; p.value.f[1] = b; p.value.f[2] = c; p.value.f[3] = d;
        return p;
    };
    const auto add = [&](const char* name, TextureHandle texture, ShaderHandle shadow, bool alphaTest = true,
                         const assets::MaterialGraph* graph = nullptr,
                         MaterialFeatureFlags features = MaterialFeatureFlags::BaseColorMap) {
        MaterialDesc desc{};
        desc.name = name;
        desc.features = features;
        desc.renderPolicy.alphaTest = alphaTest;
        desc.parameters = { param("baseColorFactor", MaterialParam::Type::Vec4, 1.f, 1.f, 1.f, 0.8f),
                        param("opacityFactor", MaterialParam::Type::Float, 0.5f),
                        param("alphaCutoff", MaterialParam::Type::Float, 0.2f),
                        param("uvScale", MaterialParam::Type::Vec2, 2.f, 3.f),
                        param("uvOffset", MaterialParam::Type::Vec2, 0.25f, 0.5f),
                        param("boxTileSize", MaterialParam::Type::Float, 0.f) };
        MaterialParam albedo{};
        albedo.name = "albedo";
        albedo.type = MaterialParam::Type::Texture;
        albedo.texture = texture;
        desc.parameters.push_back(albedo);
        desc.textureSlots = { { "albedo", MaterialTextureSemantic::BaseColor } };
        if (graph)
            AddMaterialGraphParameters(desc);
        MaterialRuntimeDesc runtime{};
        runtime.shadowFragmentShader = shadow;
        const MaterialHandle material = MaterialRuntimeBridge::RegisterMaterial(materials, std::move(desc), runtime);
        if (graph)
            SetMaterialGraph(materials, material, assets::CompileMaterialGraph(*graph), {});
        return material;
    };
    const MaterialHandle leaf = add("Leaf", cut, pbrShadow);
    const MaterialHandle leaf2 = add("Leaf2", cut, litShadow);
    const MaterialHandle solid = add("Solid", full, pbrShadow);
    const MaterialHandle own = add("Own", cut, ownShadow);
    const MaterialHandle compressed = add("Compressed", packed, pbrShadow);
    const MaterialHandle plain = add("Plain", cut, pbrShadow, false);
    const MaterialHandle untextured = add("Untextured", TextureHandle::Invalid(), pbrShadow);
    const MaterialHandle flat = add("Unlit", cut, unlitShadow);
    const MaterialHandle flatUnused = add("UnlitUnusedTexture", cut, unlitShadow, true, nullptr, MaterialFeatureFlags::None);
    // Material graphs: a plain color is opaque, whatever the texture holds; a
    // texture that is not bound is white; only the position in the world is out of reach.
    using GraphNode = assets::MaterialNodeType;
    assets::MaterialGraph graph;
    graph.nodes = { { 1u, GraphNode::Texture, 0u, 0u, {}, {}, "leaf" }, { 2u, GraphNode::Color },
                    { 3u, GraphNode::Vector2, 0u, 0u, { 2.f, 2.f, 0.f } } };
    graph.emissive = 2u;
    const MaterialHandle graphGlow = add("GraphGlow", cut, pbrShadow, true, &graph);
    graph.baseColor = 2u;
    const MaterialHandle graphColor = add("GraphColor", cut, pbrShadow, true, &graph);
    graph.baseColor = 1u;
    const MaterialHandle graphLeaf = add("GraphLeaf", cut, pbrShadow, true, &graph);
    graph.baseColor = 0u;
    graph.uvScaleLink = 3u;
    const MaterialHandle graphUv = add("GraphUv", cut, litShadow, true, &graph);
    assets::MaterialGraph worldGraph;
    worldGraph.nodes = { { 1u, GraphNode::Position }, { 2u, GraphNode::Texture, 1u, 0u, {}, {}, "leaf" } };
    worldGraph.baseColor = 2u;
    const MaterialHandle graphWorld = add("GraphWorld", cut, pbrShadow, true, &worldGraph);

    using Mode = collision::SceneBvhAlphaMode;
    sb::AlphaMaterials alpha;
    uint64_t frame = 1u;
    alpha.BeginUpdate(&materials, &registry, frame);
    const auto a = alpha.Resolve(leaf);
    CHECK(ctx, a.mode == Mode::MeshUv);
    CHECK(ctx, std::fabs(a.threshold - 0.2f / 0.4f) < 1e-5f);
    CHECK(ctx, a.uvScale[0] == 2.f && a.uvScale[1] == 3.f && a.uvOffset[0] == 0.25f && a.uvOffset[1] == 0.5f);
    const auto b = alpha.Resolve(leaf2);
    CHECK(ctx, b.mode == Mode::MeshUv && b.layer == a.layer && b.uvScale[0] == 1.f && b.uvOffset[0] == 0.f);
    CHECK(ctx, alpha.Resolve(solid).mode == Mode::Opaque);
    CHECK(ctx, alpha.Resolve(own).mode == Mode::Opaque);
    CHECK(ctx, alpha.Resolve(compressed).mode == Mode::Opaque);
    CHECK(ctx, alpha.Resolve(plain).mode == Mode::Opaque);
    CHECK(ctx, alpha.Resolve(untextured).mode == Mode::Opaque);
    const auto c = alpha.Resolve(flat);
    CHECK(ctx, c.mode == Mode::MeshUv && c.layer == a.layer && c.threshold == a.threshold && c.uvScale[0] == 1.f);
    CHECK(ctx, alpha.Resolve(flatUnused).mode == Mode::Opaque);
    CHECK_EQ(ctx, alpha.GetStats().unsupported, 2u);
    CHECK(ctx, alpha.Resolve(graphGlow) == a);
    CHECK(ctx, alpha.Resolve(graphColor).mode == Mode::Opaque);
    CHECK_EQ(ctx, alpha.GetStats().unsupported, 2u);
    CHECK(ctx, alpha.Resolve(graphLeaf).mode == Mode::Opaque);
    const auto linkedUv = alpha.Resolve(graphUv);
    CHECK(ctx, linkedUv.mode == Mode::MeshUv && linkedUv.layer == a.layer && linkedUv.uvScale[0] == 2.f &&
               linkedUv.uvScale[1] == 2.f && linkedUv.animation == 0u);
    CHECK_EQ(ctx, alpha.GetStats().unsupported, 2u);
    CHECK(ctx, alpha.Resolve(graphWorld).mode == Mode::Opaque);
    CHECK_EQ(ctx, alpha.GetStats().unsupported, 3u);
    // One warning per material, also when it is evaluated again.
    CHECK_EQ(ctx, graphWarnings, 1u);
    materials.SetFloat(graphWorld, "alphaCutoff", 0.3f);
    alpha.BeginUpdate(&materials, &registry, ++frame);
    CHECK(ctx, alpha.Resolve(graphWorld).mode == Mode::Opaque);
    CHECK_EQ(ctx, graphWarnings, 1u);
    Debug::MinLevel = oldLevel;
    Debug::SetLogObserver(nullptr);
    CHECK(ctx, alpha.Commit(device));
    CHECK(ctx, alpha.Texture().IsValid());
    CHECK_EQ(ctx, alpha.GetStats().layers, 2u);
    CHECK_EQ(ctx, alpha.GetStats().capacity, sb::AlphaMaterials::kMinLayers);
    // The layer holds the alpha, enlarged: 0 left, 200 right.
    const auto layers = alpha.CpuLayers();
    const uint8_t* row = layers.layers + size_t(a.layer) * layers.layerSize * layers.layerSize + 100u * layers.layerSize;
    CHECK_EQ(ctx, uint32_t(row[layers.layerSize / 4u]), 0u);
    CHECK_EQ(ctx, uint32_t(row[layers.layerSize * 3u / 4u]), 200u);

    // Values that do not touch the opacity change nothing, the cutoff does.
    const std::vector<MaterialHandle> used{ leaf, leaf2, solid, own, compressed, plain, untextured };
    uint64_t version = alpha.Version();
    materials.SetVec4(leaf, "baseColorFactor", math::Vec4{ 0.5f, 0.5f, 0.5f, 0.8f });
    alpha.BeginUpdate(&materials, &registry, ++frame);
    alpha.Touch(used);
    CHECK_EQ(ctx, alpha.Version(), version);
    materials.SetFloat(leaf, "alphaCutoff", 0.1f);
    alpha.BeginUpdate(&materials, &registry, ++frame);
    alpha.Touch(used);
    CHECK(ctx, alpha.Version() != version);
    CHECK(ctx, std::fabs(alpha.Resolve(leaf).threshold - 0.25f) < 1e-5f);
    // Above what the texture reaches: cut away as a whole; at 0: nothing is cut.
    materials.SetFloat(leaf, "alphaCutoff", 0.9f);
    alpha.BeginUpdate(&materials, &registry, ++frame);
    CHECK(ctx, alpha.Resolve(leaf).mode == Mode::Invisible);
    materials.SetFloat(leaf, "alphaCutoff", 0.f);
    alpha.BeginUpdate(&materials, &registry, ++frame);
    CHECK(ctx, alpha.Resolve(leaf).mode == Mode::Opaque);
    materials.SetFloat(leaf, "alphaCutoff", 0.2f);
    materials.SetFloat(leaf, "boxTileSize", 1.5f);
    alpha.BeginUpdate(&materials, &registry, ++frame);
    CHECK(ctx, alpha.Resolve(leaf).mode == Mode::BoxUv && alpha.Resolve(leaf).boxTileSize == 1.5f);

    const auto badUv = add("BadUv", cut, pbrShadow, true, &graph);
    materials.SetVec2(badUv, "uvOffset", { std::numeric_limits<float>::infinity(), 0.f });
    CHECK(ctx, alpha.Resolve(badUv).mode == Mode::Opaque);
    CHECK_EQ(ctx, alpha.GetStats().unsupported, 4u);

    // More textures than layers: the rest stays opaque until layers are free.
    std::vector<MaterialHandle> many;
    for (uint32_t i = 0u; i < sb::AlphaMaterials::kMaxLayers; ++i)
        many.push_back(add(("Many" + std::to_string(i)).c_str(),
                           addTexture("many", 600u + i, assets::TextureFormat::RGBA8_UNORM, halves), litShadow));
    uint32_t opaque = 0u;
    alpha.BeginUpdate(&materials, &registry, ++frame);
    for (const MaterialHandle m : many)
        opaque += alpha.Resolve(m).mode == Mode::Opaque ? 1u : 0u;
    CHECK_EQ(ctx, opaque, 2u);
    CHECK(ctx, alpha.Commit(device));
    CHECK_EQ(ctx, alpha.GetStats().capacity, sb::AlphaMaterials::kMaxLayers);
    for (uint32_t i = 0u; i <= sb::AlphaMaterials::kKeepFrames + 2u; ++i)
    {
        alpha.BeginUpdate(&materials, &registry, ++frame);
        alpha.Touch(many);   // the first materials are not used any more
    }
    for (uint32_t i = 0u; i <= sb::AlphaMaterials::kKeepFrames + 2u; ++i)
    {
        alpha.BeginUpdate(&materials, &registry, ++frame);
        alpha.Touch(many);
    }
    opaque = 0u;
    for (const MaterialHandle m : many)
        opaque += alpha.Resolve(m).mode == Mode::Opaque ? 1u : 0u;
    CHECK_EQ(ctx, opaque, 0u);
    version = alpha.Version();
    alpha.Release(device);
    CHECK(ctx, !alpha.Texture().IsValid() && alpha.Version() != version);
    device.Shutdown();
}

// Graphs whose holes move, and graphs that are evaluated into a layer: what
// changes with a frame, an edit, a finished job.
void TestAlphaMaterialsGraphs(test::TestContext& ctx)
{
    namespace sb = engine::renderer::addons::scene_bvh;
    using Mode = collision::SceneBvhAlphaMode;
    using Node = assets::MaterialNodeType;
    null_backend::NullDevice device;
    CHECK(ctx, device.Initialize({}));
    assets::AssetRegistry registry;
    const auto addTexture = [&](uint32_t gpu, assets::TextureFormat format) {
        auto asset = std::make_unique<assets::TextureAsset>();
        asset->state = assets::AssetState::Loaded;
        asset->width = asset->height = 8u;
        asset->format = format;
        for (uint32_t i = 0u; i < 64u; ++i)
            asset->pixelData.insert(asset->pixelData.end(), { 255, 255, 255, static_cast<uint8_t>(i % 8u < 4u ? 0u : 255u) });
        registry.SetGpuTextureAsset(TextureHandle::Make(gpu, 1u), registry.textures.Add(std::move(asset)));
        return TextureHandle::Make(gpu, 1u);
    };
    const TextureHandle leaf = addTexture(701u, assets::TextureFormat::RGBA8_UNORM);
    const TextureHandle packed = addTexture(702u, assets::TextureFormat::BC3);
    auto shader = std::make_unique<assets::ShaderAsset>();
    shader->debugName = "shaders/shadow.ps.hlsl";
    MaterialRuntimeDesc runtime{};
    runtime.shadowFragmentShader = registry.GetOrAddShader("shaders/shadow.ps.hlsl", std::move(shader));
    MaterialSystem materials;
    const auto add = [&](const assets::MaterialGraph& graph, TextureHandle texture) {
        MaterialDesc desc{};
        desc.name = "Graph";
        desc.renderPolicy.alphaTest = true;
        desc.renderPolicy.alphaCutoff = 0.5f;
        MaterialParam cutoff{};
        cutoff.name = "alphaCutoff";
        cutoff.type = MaterialParam::Type::Float;
        cutoff.value.f[0] = 0.5f;
        desc.parameters = { cutoff };
        AddMaterialGraphParameters(desc);
        const MaterialHandle material = MaterialRuntimeBridge::RegisterMaterial(materials, std::move(desc), runtime);
        const auto compiled = assets::CompileMaterialGraph(graph);
        CHECK(ctx, compiled.Active());
        std::array<TextureHandle, assets::kMaterialGraphMaxTextures> textures{};
        for (size_t i = 0u; i < textures.size(); ++i)
            if (!compiled.textures[i].empty())
                textures[i] = texture;
        SetMaterialGraph(materials, material, compiled, textures);
        return material;
    };
    assets::MaterialGraph scroll;
    scroll.nodes = { { 1u, Node::Texture, 0u, 0u, {}, {}, "leaf" } };
    scroll.nodes[0].uvScroll = { 0.25f, 0.f };
    scroll.baseColor = 1u;
    assets::MaterialGraph both;   // two samples of different tiling, tinted
    both.nodes = { { 1u, Node::Texture, 0u, 0u, {}, {}, "leaf" }, { 2u, Node::Texture, 0u, 0u, {}, {}, "leaf" },
                   { 3u, Node::Multiply, 1u, 2u }, { 4u, Node::Color }, { 5u, Node::Multiply, 3u, 4u } };
    both.nodes[1].uvScale = { 2.f, 1.f };
    both.baseColor = 5u;

    sb::AlphaMaterials alpha;
    uint64_t frame = 1u;
    alpha.BeginUpdate(&materials, &registry, frame, 1.f);
    const MaterialHandle moving = add(scroll, leaf);
    const auto first = alpha.Resolve(moving);
    CHECK(ctx, first.mode == Mode::MeshUv && first.animation != 0u && first.uvOffset[0] == 0.25f);
    CHECK_EQ(ctx, alpha.GetStats().animated, 1u);
    // The next frame: another place, the same holes, no new version.
    uint64_t version = alpha.Version();
    alpha.BeginUpdate(&materials, &registry, ++frame, 3.f);
    const auto later = alpha.Resolve(moving);
    CHECK(ctx, later.uvOffset[0] == 0.75f && later == first && !later.SamePlace(first));
    CHECK_EQ(ctx, alpha.Version(), version);
    // An edit that leaves the shape alone, and one that does not.
    materials.SetVec4(moving, "graphNode7", math::Vec4{ 1.f, 2.f, 3.f, 0.f });
    alpha.BeginUpdate(&materials, &registry, ++frame, 3.f);
    CHECK(ctx, alpha.Resolve(moving) == first && alpha.Version() == version);
    materials.SetFloat(moving, "alphaCutoff", 0.25f);
    alpha.BeginUpdate(&materials, &registry, ++frame, 3.f);
    CHECK(ctx, !(alpha.Resolve(moving) == first) && alpha.Version() != version);

    // Evaluated in place without workers; two materials that differ in color share the layer.
    const auto baked = alpha.Resolve(add(both, leaf));
    CHECK(ctx, baked.mode == Mode::MeshUv && baked.animation == 0u && !baked.unitUv);
    both.nodes[3].value = { 1.f, 0.f, 0.f };
    const MaterialHandle tinted = add(both, leaf);
    CHECK(ctx, alpha.Resolve(tinted) == baked);
    CHECK_EQ(ctx, alpha.GetStats().baked, 1u);
    // Open: the right half of the texture, and there the second and fourth quarter.
    const auto texel = [&](const collision::SceneBvhAlpha& a, float u) {
        const auto layers = alpha.CpuLayers();
        return uint32_t(layers.layers[(size_t(a.layer) * layers.layerSize + 100u) * layers.layerSize + size_t(u * float(layers.layerSize))]);
    };
    CHECK(ctx, texel(baked, 0.375f) == 0u && texel(baked, 0.625f) == 0u && texel(baked, 0.875f) == 255u);
    // Compressed: reported, opaque.
    CHECK(ctx, alpha.Resolve(add(both, packed)).mode == Mode::Opaque);
    CHECK(ctx, alpha.Resolve(add(scroll, packed)).mode == Mode::Opaque);
    CHECK_EQ(ctx, alpha.GetStats().unsupported, 2u);
    CHECK(ctx, alpha.Commit(device));

    // With workers the material keeps its holes until the new layer is there.
    jobs::JobSystem jobSystem;
    jobSystem.Initialize(1u);
    alpha.SetJobSystem(&jobSystem);
    std::promise<void> gate;
    std::shared_future<void> open = gate.get_future().share();
    CHECK(ctx, jobSystem.Dispatch([open] { open.wait(); }));
    both.nodes[1].uvScale = { 4.f, 1.f };
    SetMaterialGraph(materials, tinted, assets::CompileMaterialGraph(both), { leaf, leaf });
    version = alpha.Version();
    for (int i = 0; i < 3; ++i)
    {
        alpha.BeginUpdate(&materials, &registry, ++frame);
        CHECK(ctx, alpha.Resolve(tinted) == baked && alpha.Version() == version);
        CHECK_EQ(ctx, alpha.GetStats().baking, 1u);
    }
    const auto fresh = alpha.Resolve(add(both, leaf));   // waits for the same job
    CHECK(ctx, fresh.mode == Mode::Opaque);
    CHECK_EQ(ctx, alpha.GetStats().baking, 2u);
    CHECK_EQ(ctx, alpha.GetStats().bakeJobs, 1u);
    gate.set_value();
    jobSystem.WaitIdle();
    alpha.BeginUpdate(&materials, &registry, ++frame);
    const auto replaced = alpha.Resolve(tinted);
    CHECK(ctx, replaced.mode == Mode::MeshUv && replaced.layer != baked.layer && alpha.Version() != version);
    CHECK_EQ(ctx, alpha.GetStats().baking, 0u);
    CHECK_EQ(ctx, alpha.GetStats().baked, 2u);

    // Released while a job runs: the job ends on its own.
    std::promise<void> last;
    std::shared_future<void> opened = last.get_future().share();
    CHECK(ctx, jobSystem.Dispatch([opened] { opened.wait(); }));
    both.nodes[1].uvScale = { 5.f, 1.f };
    (void)alpha.Resolve(add(both, leaf));
    CHECK_EQ(ctx, alpha.GetStats().baking, 1u);
    alpha.Release(device);
    last.set_value();
    jobSystem.WaitIdle();
    jobSystem.Shutdown();
    device.Shutdown();
}

// What the review of the graph shadows found.
void TestAlphaMaterialsEdges(test::TestContext& ctx)
{
    namespace sb = engine::renderer::addons::scene_bvh;
    using Mode = collision::SceneBvhAlphaMode;
    using Node = assets::MaterialNodeType;
    null_backend::NullDevice device;
    CHECK(ctx, device.Initialize({}));
    assets::AssetRegistry registry;
    const auto addTexture = [&](uint32_t gpu) {
        auto asset = std::make_unique<assets::TextureAsset>();
        asset->state = assets::AssetState::Loaded;
        asset->width = asset->height = 8u;
        for (uint32_t i = 0u; i < 64u; ++i)
            asset->pixelData.insert(asset->pixelData.end(), { 255, 255, 255, static_cast<uint8_t>(i % 8u < 4u ? 0u : 255u) });
        registry.SetGpuTextureAsset(TextureHandle::Make(gpu, 1u), registry.textures.Add(std::move(asset)));
        return TextureHandle::Make(gpu, 1u);
    };
    const TextureHandle leaf = addTexture(711u);
    auto shader = std::make_unique<assets::ShaderAsset>();
    shader->debugName = "shaders/shadow.ps.hlsl";
    MaterialRuntimeDesc runtime{};
    runtime.shadowFragmentShader = registry.GetOrAddShader("shaders/shadow.ps.hlsl", std::move(shader));
    MaterialSystem materials;
    const auto add = [&](const assets::MaterialGraph& graph, float cutoff = 0.5f, float factor = 1.f, TextureHandle texture = {}) {
        MaterialDesc desc{};
        desc.name = "Edge";
        desc.renderPolicy.alphaTest = true;
        for (const auto& [name, value] : { std::pair{ "alphaCutoff", cutoff }, std::pair{ "opacityFactor", factor } })
        {
            MaterialParam param{};
            param.name = name;
            param.type = MaterialParam::Type::Float;
            param.value.f[0] = value;
            desc.parameters.push_back(param);
        }
        AddMaterialGraphParameters(desc);
        const MaterialHandle material = MaterialRuntimeBridge::RegisterMaterial(materials, std::move(desc), runtime);
        const auto compiled = assets::CompileMaterialGraph(graph);
        CHECK(ctx, compiled.Active());
        std::array<TextureHandle, assets::kMaterialGraphMaxTextures> textures{};
        for (size_t i = 0u; i < textures.size(); ++i)
            if (!compiled.textures[i].empty())
                textures[i] = texture.IsValid() ? texture : leaf;
        SetMaterialGraph(materials, material, compiled, textures);
        return material;
    };
    assets::MaterialGraph tiled;
    tiled.nodes = { { 1u, Node::Texture, 0u, 0u, {}, {}, "leaf" } };
    tiled.baseColor = 1u;
    sb::AlphaMaterials alpha;
    uint64_t frame = 1u;
    alpha.BeginUpdate(&materials, &registry, frame);

    // A texture that is taken away after a draw: white from then on.
    const MaterialHandle bare = add(tiled);
    CHECK(ctx, alpha.Resolve(bare).mode == Mode::MeshUv);
    (void)materials.GetCBData(bare);
    materials.SetTexture(bare, "graphTexture0", TextureHandle::Invalid());
    alpha.BeginUpdate(&materials, &registry, ++frame);
    CHECK(ctx, alpha.Resolve(bare).mode == Mode::Opaque);
    CHECK_EQ(ctx, alpha.GetStats().unsupported, 0u);

    // A tiny share of the texture still decides, and moving it changes nothing about that.
    assets::MaterialGraph faint;
    faint.nodes = { { 1u, Node::Texture, 0u, 0u, {}, {}, "leaf" }, { 2u, Node::Color },
                    { 3u, Node::Mix, 1u, 2u, { 1.f, 1.f, 0.9995f } }, { 4u, Node::Mix, 3u, 2u, { 1.f, 1.f, 0.9995f } } };
    faint.baseColor = 4u;
    const auto still = alpha.Resolve(add(faint, 1.f));
    faint.nodes[0].uvScroll = { 0.1f, 0.f };
    const auto moving = alpha.Resolve(add(faint, 1.f));
    CHECK(ctx, still.mode == Mode::MeshUv && still.threshold > 0.f && still.threshold <= 1.f);
    CHECK(ctx, moving.animation != 0u && moving.threshold == still.threshold);

    faint.nodes[0].uvScroll = {};
    faint.nodes[2].value.z = faint.nodes[3].value.z = 0.99f;
    const auto nearWhite = alpha.Resolve(add(faint, 1.f));
    CHECK(ctx, nearWhite.mode == Mode::MeshUv && nearWhite.threshold == 1.f);
    CHECK(ctx, alpha.Resolve(add(faint, 1.01f)).mode == Mode::Invisible);
    faint.baseColor = 3u;
    faint.nodes[2].value.z = 0.9999995f;
    CHECK(ctx, alpha.Resolve(add(faint, 1.f)).mode == Mode::MeshUv);

    // Negative factors: 0 * -1 >= 0 keeps the open texels, which no threshold can say.
    CHECK(ctx, alpha.Resolve(add(tiled, 0.5f, -1.f)).mode == Mode::Invisible);
    CHECK(ctx, alpha.Resolve(add(tiled, -1.f, -1.f)).mode == Mode::Opaque);
    CHECK_EQ(ctx, alpha.GetStats().unsupported, 0u);
    CHECK(ctx, alpha.Resolve(add(tiled, 0.f, -1.f)).mode == Mode::Opaque);
    CHECK_EQ(ctx, alpha.GetStats().unsupported, 1u);
    // Not a number: reported, and asked for once.
    const MaterialHandle broken = add(tiled);
    materials.SetVec4(broken, "graphUV0", math::Vec4{ std::nanf(""), 1.f, 0.f, 0.f });
    CHECK(ctx, alpha.Resolve(broken).mode == Mode::Opaque);
    CHECK_EQ(ctx, alpha.GetStats().unsupported, 2u);

    // Half-float alpha is not necessarily in [0,1]. Do not infer invisible
    // from a negative factor or convert NaN to a byte.
    const auto halfTexture = [&](uint32_t id, uint8_t high) {
        auto image = std::make_unique<assets::TextureAsset>();
        image->width = image->height = 1u;
        image->format = assets::TextureFormat::RGBA16F;
        image->pixelData = { 0, 0, 0, 0, 0, 0, 0, high };
        const auto texture = TextureHandle::Make(id, 1u);
        registry.SetGpuTextureAsset(texture, registry.textures.Add(std::move(image)));
        return texture;
    };
    CHECK(ctx, alpha.Resolve(add(tiled, 0.5f, -1.f, halfTexture(713u, 0xbcu))).mode == Mode::Opaque);
    CHECK(ctx, alpha.Resolve(add(tiled, -1.f, -1.f, halfTexture(714u, 0x40u))).mode == Mode::Invisible);
    CHECK(ctx, alpha.Resolve(add(tiled, 0.5f, 1.f, halfTexture(715u, 0x7eu))).mode == Mode::Opaque);
    CHECK_EQ(ctx, alpha.GetStats().unsupported, 3u);
    assets::MaterialGraph failed = tiled;
    failed.nodes.push_back({ 2u, Node::Multiply, 1u, 1u });
    failed.baseColor = 2u;
    const auto invalid = add(failed, 0.5f, 1.f, halfTexture(716u, 0x7eu));
    CHECK(ctx, alpha.Resolve(invalid).mode == Mode::Opaque);
    CHECK(ctx, alpha.GetStats().unsupported == 4u && alpha.GetStats().baking == 0u);

    // A layer that gets other texels is another one, also with the same number.
    const uint32_t layersBefore = alpha.GetStats().layers;
    const auto before = alpha.Resolve(add(tiled));
    frame += sb::AlphaMaterials::kKeepFrames + 1u;
    alpha.BeginUpdate(&materials, &registry, frame);
    CHECK(ctx, layersBefore > 0u && alpha.GetStats().layers == 0u);
    const auto after = alpha.Resolve(add(tiled, 0.5f, 1.f, addTexture(712u)));
    CHECK(ctx, after.layer == before.layer && after.threshold == before.threshold && !(after == before));

    // Many graphs at once: a few at work, the others wait, and no more than there are layers.
    jobs::JobSystem jobSystem;
    jobSystem.Initialize(1u);
    alpha.SetJobSystem(&jobSystem);
    std::promise<void> gate;
    std::shared_future<void> open = gate.get_future().share();
    CHECK(ctx, jobSystem.Dispatch([open] { open.wait(); }));
    assets::MaterialGraph both;
    both.nodes = { { 1u, Node::Texture, 0u, 0u, {}, {}, "leaf" }, { 2u, Node::Texture, 0u, 0u, {}, {}, "leaf" },
                   { 3u, Node::Multiply, 1u, 2u } };
    both.baseColor = 3u;
    // Exceptions in a background evaluation must publish failure, too.
    sb::detail::OpacityBakeResult failedJob;
    CHECK(ctx, jobSystem.Dispatch([&] {
        failedJob.Run([]() -> std::vector<uint8_t> { throw std::bad_alloc{}; });
    }, jobs::JobPriority::Background));
    // A queued bake owns the last layer, even when a direct texture arrives.
    for (uint32_t i = 0; i < sb::AlphaMaterials::kMaxLayers - 2u; ++i)
        CHECK(ctx, alpha.Resolve(add(tiled, 0.5f, 1.f, addTexture(800u + i))).mode == Mode::MeshUv);
    const auto reserved = add(both);
    (void)alpha.Resolve(reserved);
    CHECK_EQ(ctx, alpha.GetStats().bakeJobs, 1u);
    CHECK(ctx, alpha.Resolve(add(tiled)).mode == Mode::Opaque);
    CHECK_EQ(ctx, alpha.GetStats().layers, sb::AlphaMaterials::kMaxLayers - 1u);
    // Registry changes and Release cannot bypass the worker limit.
    alpha.BeginUpdate(nullptr, nullptr, ++frame);
    CHECK_EQ(ctx, alpha.GetStats().bakeJobs, 1u);
    alpha.Release(device);
    CHECK_EQ(ctx, alpha.GetStats().bakeJobs, 1u);
    alpha.SetJobSystem(&jobSystem);
    alpha.BeginUpdate(&materials, &registry, ++frame);
    std::vector<MaterialHandle> many;
    // The scrolling one becomes such a graph too: its old holes keep moving while it waits.
    assets::MaterialGraph scroll = tiled;
    scroll.nodes[0].uvScroll = { 0.25f, 0.f };
    const MaterialHandle changing = add(scroll);
    CHECK(ctx, alpha.Resolve(changing).uvOffset[0] == 0.f);
    for (uint32_t i = 0u; i < sb::AlphaMaterials::kMaxLayers + 6u; ++i)
    {
        both.nodes[1].uvScale = { 2.f + float(i), 1.f };
        many.push_back(add(both));
        CHECK(ctx, alpha.Resolve(many.back()).mode == Mode::Opaque);
        CHECK(ctx, alpha.GetStats().bakeJobs <= sb::AlphaMaterials::kMaxBakes);
    }
    CHECK_EQ(ctx, alpha.GetStats().bakeJobs, sb::AlphaMaterials::kMaxBakes);
    SetMaterialGraph(materials, changing, assets::CompileMaterialGraph(both), { leaf, leaf });
    alpha.BeginUpdate(&materials, &registry, ++frame, 1.f);
    CHECK(ctx, alpha.Resolve(changing).uvOffset[0] == 0.25f);
    alpha.BeginUpdate(&materials, &registry, ++frame, 2.f);
    CHECK(ctx, alpha.Resolve(changing).uvOffset[0] == 0.5f);
    gate.set_value();
    const auto useAll = [&] {
        alpha.Touch(many);
        alpha.BeginUpdate(&materials, &registry, ++frame);
        CHECK(ctx, alpha.GetStats().bakeJobs <= sb::AlphaMaterials::kMaxBakes);
        jobSystem.WaitIdle();
    };
    for (uint32_t i = 0u; i < 40u; ++i)
        useAll();
    CHECK(ctx, failedJob.Done() && failedJob.texels.empty());
    const auto stats = alpha.GetStats();
    CHECK_EQ(ctx, stats.layers, sb::AlphaMaterials::kMaxLayers);
    CHECK_EQ(ctx, stats.baking, 0u);
    CHECK(ctx, stats.unsupported >= 6u && stats.unsupported <= 10u);
    alpha.Release(device);
    jobSystem.Shutdown();

    // A fixed graph UV can select a single texel even without smaller mips.
    assets::TextureAsset large{};
    large.width = 2048u;
    large.height = 1024u;
    large.format = assets::TextureFormat::R8_UNORM;
    large.pixelData.resize(size_t(large.width) * large.height);
    for (size_t i = 0u; i < large.pixelData.size(); ++i)
        large.pixelData[i] = i % 4u < 2u ? 255u : 0u;
    MaterialGraphImage reduced{};
    CHECK(ctx, sb::ReadGraphImage(large, 512u, false, reduced));
    CHECK(ctx, reduced.width == 2048u && reduced.height == 1024u);
    CHECK_EQ(ctx, reduced.Sample(0.5f / 2048.f, 0.5f).x, 1.f);
    CHECK_EQ(ctx, reduced.Sample(2.5f / 2048.f, 0.5f).x, 0.f);
    device.Shutdown();
}

// Holes that move do not keep the scene awake, and the GPU gets the instances
// between the first and the last of them.
void TestAnimatedAlpha(test::TestContext& ctx)
{
    namespace sb = engine::renderer::addons::scene_bvh;
    class CaptureDevice final : public null_backend::NullDevice
    {
    public:
        bool UploadBufferData(BufferHandle handle, const void* data, size_t size, size_t offset = 0u) override
        {
            uploads.push_back({ handle, offset, size });
            if (handle == fail)
                return false;
            return NullDevice::UploadBufferData(handle, data, size, offset);
        }
        struct Upload { BufferHandle handle; size_t offset, size; };
        std::vector<Upload> uploads;
        BufferHandle fail;
    };
    CaptureDevice device;
    CHECK(ctx, device.Initialize({}));
    ecs::ComponentMetaRegistry components;
    RegisterCoreComponents(components);
    RegisterMeshRendererComponents(components);
    ecs::World world(components);
    Scene scene(world);
    assets::AssetRegistry registry;
    const auto addMesh = [&](const char* name, float uvMax) {
        auto asset = std::make_unique<assets::MeshAsset>();
        asset->state = assets::AssetState::Loaded;
        auto& sub = asset->submeshes.emplace_back();
        sub.positions = { 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f };
        sub.indices = { 0u, 1u, 2u };
        sub.uvs = { 0.f, 0.f, uvMax, 0.f, 0.f, uvMax };
        return registry.GetOrAddMesh(name, std::move(asset));
    };
    const MeshHandle unit = addMesh("unit.mesh", 1.f), wide = addMesh("wide.mesh", 2.f);
    auto image = std::make_unique<assets::TextureAsset>();
    image->state = assets::AssetState::Loaded;
    image->width = image->height = 8u;
    image->format = assets::TextureFormat::RGBA8_UNORM;
    for (uint32_t i = 0u; i < 64u; ++i)
        image->pixelData.insert(image->pixelData.end(), { 255, 255, 255, static_cast<uint8_t>(i % 8u < 4u ? 0u : 255u) });
    const TextureHandle leaf = TextureHandle::Make(801u, 1u);
    registry.SetGpuTextureAsset(leaf, registry.textures.Add(std::move(image)));
    auto shader = std::make_unique<assets::ShaderAsset>();
    shader->debugName = "shaders/shadow.ps.hlsl";
    MaterialRuntimeDesc runtime{};
    runtime.shadowFragmentShader = registry.GetOrAddShader("shaders/shadow.ps.hlsl", std::move(shader));
    MaterialSystem materials;
    using Node = assets::MaterialNodeType;
    const auto addMaterial = [&](const assets::MaterialGraph* graph) {
        MaterialDesc desc{};
        desc.name = "Moving";
        if (graph)
        {
            desc.renderPolicy.alphaTest = true;
            desc.renderPolicy.alphaCutoff = 0.5f;
            AddMaterialGraphParameters(desc);
        }
        const MaterialHandle material = MaterialRuntimeBridge::RegisterMaterial(materials, std::move(desc), runtime);
        if (graph)
            SetMaterialGraph(materials, material, assets::CompileMaterialGraph(*graph), { leaf, leaf });
        return material;
    };
    assets::MaterialGraph scroll;
    scroll.nodes = { { 1u, Node::Texture, 0u, 0u, {}, {}, "leaf" } };
    scroll.nodes[0].uvScroll = { 0.5f, 0.f };
    scroll.baseColor = 1u;
    assets::MaterialGraph uneven;   // does not repeat outside of 0..1
    uneven.nodes = { { 1u, Node::Texture, 0u, 0u, {}, {}, "leaf" }, { 2u, Node::Texture, 0u, 0u, {}, {}, "leaf" },
                     { 3u, Node::Multiply, 1u, 2u } };
    uneven.nodes[1].uvScale = { 1.5f, 1.f };
    uneven.baseColor = 3u;
    const MaterialHandle solid = addMaterial(nullptr), moving = addMaterial(&scroll), bent = addMaterial(&uneven);
    std::vector<EntityID> entities;
    const auto place = [&](MeshHandle mesh, MaterialHandle material) {
        const EntityID id = scene.CreateEntity("caster");
        world.Add<MeshComponent>(id, mesh);
        world.Add<MaterialComponent>(id, material);
        scene.SetLocalPosition(id, Vec3{ 3.f * float(entities.size()), 0.f, 0.f });
        entities.push_back(id);
    };
    for (uint32_t i = 0u; i < 10u; ++i)
        place(unit, i == 4u || i == 6u ? moving : solid);
    place(unit, bent);
    place(wide, bent);
    scene.PropagateTransforms();

    RenderSceneSnapshot snapshot;
    RenderView view{};
    view.enableDepthPrepass = true;
    SceneExtractionContext extraction(world, snapshot, &view);
    extraction.assetRegistry = &registry;
    extraction.materials = &materials;
    extraction.frameId = 1u;
    sb::SceneBvhResources resources;
    resources.RegisterUser(sb::User::Shadows, [] { return true; });
    const auto step = [&](float time) {
        ++extraction.frameId;
        extraction.timeSeconds = time;
        device.uploads.clear();
        return resources.Update(device, extraction);
    };
    auto shared = step(0.f);
    CHECK(ctx, shared && shared->gpu.instanceCount == 12u);
    if (!shared)
        return;
    const SceneBvh& bvh = shared->bvh.Scene();
    const auto index = [&](size_t i) { return bvh.FindInstance(mesh_renderer::MeshSceneBvh::InstanceKey(entities[i], 0u)); };
    const auto mode = [&](size_t i) { return (bvh.Instances()[index(i)].flags >> collision::kSceneBvhAlphaModeShift) & 3u; };
    // The graph that does not repeat fits the mesh inside 0..1 only.
    CHECK_EQ(ctx, mode(10u), static_cast<uint32_t>(collision::SceneBvhAlphaMode::MeshUv));
    CHECK(ctx, !shared->gpu.opaqueOnly);
    CHECK_EQ(ctx, mode(11u), static_cast<uint32_t>(collision::SceneBvhAlphaMode::Opaque));
    CHECK_EQ(ctx, resources.AlphaStats().unsupported, 1u);

    // Validation started before the first motion must keep that frame.
    engine::renderer::addons::surface_cache::SurfaceCacheValidation validation;
    CHECK_EQ(ctx, bvh.AlphaMotionVersion(), 0u);
    validation.Capture(bvh);
    // Moving holes: no change list, the scene comes to rest.
    for (uint32_t i = 1u; i <= SceneBvh::kRestingFrames + 1u; ++i)
    {
        (void)step(0.01f * float(i));
        CHECK(ctx, bvh.Changes().empty());
        if (i == validation.kReadbackFrames)
        {
            const auto moved = index(4u);
            CHECK(ctx, validation.Matches(bvh));
            CHECK(ctx, validation.instances.size() > moved && validation.instances[moved].alphaUvOffsetU == 0.f);
            CHECK(ctx, bvh.WideInstances()[moved].alphaUvOffsetU > 0.f);
        }
    }
    CHECK(ctx, bvh.Settled());
    const uint64_t version = bvh.Version();
    const uint32_t uploads = shared->gpu.uploads, motions = shared->gpu.alphaMotionUploads;
    (void)step(1.5f);
    CHECK(ctx, bvh.Changes().empty() && bvh.Settled() && bvh.Version() == version);
    const uint32_t low = std::min(index(4u), index(6u)), high = std::max(index(4u), index(6u));
    CHECK_EQ(ctx, bvh.Instances()[low].alphaUvOffsetU, 0.75f);
    CHECK_EQ(ctx, bvh.WideInstances()[high].alphaUvOffsetU, 0.75f);
    CHECK(ctx, !validation.Matches(bvh));   // resting flags have since changed
    CHECK_EQ(ctx, shared->gpu.uploads, uploads);
    CHECK_EQ(ctx, shared->gpu.alphaMotionUploads, motions + 1u);
    CHECK(ctx, !shared->gpu.opaqueOnly);
    CHECK_EQ(ctx, device.uploads.size(), size_t(1));
    if (device.uploads.size() == 1u)
    {
        CHECK(ctx, device.uploads[0].handle == shared->gpu.instances);
        CHECK_EQ(ctx, device.uploads[0].offset, low * sizeof(collision::GpuBvhInstance));
        CHECK_EQ(ctx, device.uploads[0].size, (high + 1u - low) * sizeof(collision::GpuBvhInstance));
    }
    // A ray through the holes: the left half of the texture is open, half a turn later it is closed.
    collision::BvhAlphaContext alpha = resources.Alpha().CpuLayers();
    alpha.uvs = bvh.AlphaUvs().data();
    const auto blocked = [&] { return bvh.TraceAny(Vec3{ 12.2f, 0.2f, 1.f }, Vec3{ 0.f, 0.f, -1.f }, 0.f, 10.f, nullptr, &alpha); };
    (void)step(2.f);
    CHECK(ctx, !blocked());
    (void)step(3.f);
    CHECK(ctx, blocked());
    // The time stands still: nothing to upload.
    (void)step(3.f);
    CHECK(ctx, device.uploads.empty());
    // A failed upload is caught up with, whole.
    device.fail = shared->gpu.instances;
    CHECK(ctx, !step(4.f));
    CHECK(ctx, !step(4.5f));
    device.fail = {};
    CHECK(ctx, step(5.f) == shared);
    CHECK(ctx, device.uploads.size() == 1u && device.uploads[0].offset == 0u &&
               device.uploads[0].size == 12u * sizeof(collision::GpuBvhInstance));

    // Something else moves meanwhile: one change, and it is not the holes.
    scene.SetLocalPosition(entities[0], Vec3{ 0.f, 5.f, 0.f });
    scene.PropagateTransforms();
    (void)step(5.5f);
    // (checked below; a whole upload that fails is done again, not only its moved part)
    device.fail = shared->gpu.instances;
    scene.SetLocalPosition(entities[1], Vec3{ 3.f, 5.f, 0.f });
    scene.PropagateTransforms();
    const uint32_t wholeUploads = shared->gpu.uploads;
    CHECK(ctx, !step(5.5f));
    device.fail = {};
    CHECK(ctx, step(5.5f) == shared);
    CHECK(ctx, std::any_of(device.uploads.begin(), device.uploads.end(), [&](const auto& u) {
        return u.handle == shared->gpu.instances && u.offset == 0u && u.size == 12u * sizeof(collision::GpuBvhInstance);
    }));
    CHECK_EQ(ctx, shared->gpu.uploads, wholeUploads + 1u);
    scene.SetLocalPosition(entities[0], Vec3{ 0.f, 6.f, 0.f });
    scene.PropagateTransforms();
    (void)step(5.5f);
    CHECK(ctx, bvh.Changes().size() == 1u && bvh.Changes()[0].entity == entities[0].value);
    CHECK_EQ(ctx, bvh.Instances()[index(4u)].alphaUvOffsetU, 0.75f);
    CHECK_EQ(ctx, bvh.WideInstances()[index(4u)].alphaUvOffsetU, 0.75f);
    // Other holes are a change.
    materials.SetFloat(moving, "alphaCutoff", 0.4f);
    scroll.nodes[0].uvScale = { 2.f, 2.f };
    SetMaterialGraph(materials, moving, assets::CompileMaterialGraph(scroll), { leaf });
    (void)step(5.6f);
    CHECK_EQ(ctx, bvh.Changes().size(), size_t(2));
    CHECK(ctx, !bvh.Changes().empty() && bvh.Changes()[0].kind == SceneBvhChangeKind::Appearance);
    resources.Release(device);
    device.Shutdown();
}

// Two materials share an albedo texture. Loading the second one uploads nothing
// again, and where the texture is uploaded again (other color space, changed
// file), the material that still holds the older GPU texture keeps its holes.
void TestAlphaMaterialsSharedTexture(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    namespace sb = engine::renderer::addons::scene_bvh;
    using Mode = collision::SceneBvhAlphaMode;
    const fs::path root = fs::temp_directory_path() / "krom_alpha_materials_shared_texture";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);
    const auto stamp = fs::file_time_type::clock::now();
    const auto writeTexture = [&](int holeColumns, int seconds) {
        {
            std::ofstream out(root / "leaf.tex");
            out << "8 8\n";
            for (int i = 0; i < 64; ++i)
                out << "10 20 30 " << (i % 8 < holeColumns ? 0 : 255) << "\n";
        }
        fs::last_write_time(root / "leaf.tex", stamp + std::chrono::seconds(seconds));
    };
    writeTexture(4, 0);
    std::ofstream(root / "first.mat") << "template pbr-lit\nbaseColorTexture leaf.tex\n";
    std::ofstream(root / "second.mat") << "template legacy-lit\nbaseColorTexture leaf.tex\n";
    std::ofstream(root / "linear.mat") << "template legacy-lit\nmetallicRoughnessTexture leaf.tex\n";

    null_backend::NullDevice device;
    CHECK(ctx, device.Initialize({}));
    {
        assets::AssetRegistry registry;
        assets::AssetPipeline pipeline(registry, &device);
        pipeline.SetAssetRoot(root);
        CHECK(ctx, pipeline.LoadMaterial("first.mat").IsValid());
        pipeline.UploadPendingGpuAssets();
        const TextureHandle asset = pipeline.LoadTexture("leaf.tex");
        const TextureHandle first = pipeline.GetGpuTexture(asset);
        CHECK(ctx, first.IsValid());
        CHECK(ctx, pipeline.LoadMaterial("second.mat").IsValid());
        pipeline.UploadPendingGpuAssets();
        CHECK(ctx, pipeline.GetGpuTexture(asset) == first);

        auto shader = std::make_unique<assets::ShaderAsset>();
        shader->debugName = "shaders/shadow_pbr.ps.hlsl";
        MaterialRuntimeDesc runtime{};
        runtime.shadowFragmentShader = registry.GetOrAddShader("shaders/shadow_pbr.ps.hlsl", std::move(shader));
        MaterialSystem materials;
        const auto addMaterial = [&](const char* name, TextureHandle texture) {
            MaterialDesc desc{};
            desc.name = name;
            desc.features = MaterialFeatureFlags::BaseColorMap;
            desc.renderPolicy.alphaTest = true;
            desc.renderPolicy.alphaCutoff = 0.5f;
            MaterialParam albedo{};
            albedo.name = "albedo";
            albedo.type = MaterialParam::Type::Texture;
            albedo.texture = texture;
            desc.parameters = { albedo };
            desc.textureSlots = { { "albedo", MaterialTextureSemantic::BaseColor } };
            return MaterialRuntimeBridge::RegisterMaterial(materials, std::move(desc), runtime);
        };
        sb::AlphaMaterials alpha;
        uint64_t frame = 1u;
        const auto holeTexels = [&](const collision::SceneBvhAlpha& a) {
            const auto layers = alpha.CpuLayers();
            const size_t size = layers.layerSize;
            const uint8_t* row = layers.layers + a.layer * size * size + size / 2u * size;
            return static_cast<uint32_t>(std::count_if(row, row + size, [](uint8_t t) { return t < 128u; }));
        };

        // Now read as linear data: a new GPU texture, the same texels.
        CHECK(ctx, pipeline.LoadMaterial("linear.mat").IsValid());
        pipeline.UploadPendingGpuAssets();
        const TextureHandle second = pipeline.GetGpuTexture(asset);
        CHECK(ctx, second.IsValid() && second != first);
        alpha.BeginUpdate(&materials, &registry, frame);
        const auto older = alpha.Resolve(addMaterial("Older", first));
        const auto newer = alpha.Resolve(addMaterial("Newer", second));
        CHECK(ctx, older.mode == Mode::MeshUv);
        CHECK(ctx, newer.mode == Mode::MeshUv);
        CHECK_EQ(ctx, alpha.GetStats().unsupported, 0u);
        if (older.mode == Mode::MeshUv)
            CHECK(ctx, holeTexels(older) > 240u && holeTexels(older) < 272u);   // half of 512

        // The file changed, nothing uploaded yet, then uploaded: still the same asset.
        writeTexture(2, 10);
        CHECK(ctx, pipeline.LoadTexture("leaf.tex") == asset);
        alpha.BeginUpdate(&materials, &registry, ++frame);
        const auto reloaded = alpha.Resolve(addMaterial("Reloaded", first));
        CHECK(ctx, reloaded.mode == Mode::MeshUv);
        pipeline.UploadPendingGpuAssets();
        const TextureHandle third = pipeline.GetGpuTexture(asset);
        CHECK(ctx, third.IsValid() && third != second);
        const auto changed = alpha.Resolve(addMaterial("Changed", third));
        CHECK(ctx, changed.mode == Mode::MeshUv);
        if (changed.mode == Mode::MeshUv)
            CHECK(ctx, holeTexels(changed) > 112u && holeTexels(changed) < 144u);   // a quarter

        // The GPU texture from before the reload keeps the texels it was made from.
        for (const auto& [texture, holes] : { std::pair{ first, 4u }, std::pair{ second, 4u }, std::pair{ third, 2u } })
        {
            const assets::TextureAsset* source = registry.FindTextureByGpuTexture(texture);
            std::vector<uint8_t> texels(64u);
            CHECK(ctx, source && sb::ResampleAlpha(*source, 8u, texels.data()));
            CHECK_EQ(ctx, static_cast<uint32_t>(std::count(texels.begin(), texels.begin() + 8, uint8_t{ 0 })), holes);
        }

        // A GPU texture no asset was uploaded to still has no alpha to read.
        CHECK(ctx, alpha.Resolve(addMaterial("Unknown", TextureHandle::Make(4000u, 1u))).mode == Mode::Opaque);
        CHECK_EQ(ctx, alpha.GetStats().unsupported, 1u);
        alpha.Release(device);
    }
    // The second role reuses the already decoded image. Both old GPU
    // handles must still resolve to their own pixels across repeated reloads.
    assets::AssetRegistry snapshots;
    TextureHandle oldColor{}, oldData{};
    {
        assets::AssetPipeline pipeline(snapshots, &device);
        pipeline.SetAssetRoot(root);
        const auto load = [&](uint8_t red, int seconds) {
            uint8_t bmp[58] = { 'B','M',58,0,0,0,0,0,0,0,54,0,0,0,40,0,0,0,1,0,0,0,1,0,0,0,1,0,24,0 };
            bmp[56] = red;
            std::ofstream(root / "roles.bmp", std::ios::binary).write(reinterpret_cast<const char*>(bmp), sizeof(bmp));
            fs::last_write_time(root / "roles.bmp", stamp + std::chrono::seconds(seconds));
            const auto color = pipeline.LoadTexture("roles.bmp");
            const auto linear = pipeline.LoadTexture("roles.bmp", assets::TextureLoadRole::LinearData);
            pipeline.UploadPendingGpuAssets();
            return std::pair{ pipeline.GetGpuTexture(color), pipeline.GetGpuTexture(linear) };
        };
        const auto red = [&](TextureHandle handle) {
            const auto* asset = snapshots.FindTextureByGpuTexture(handle);
            return asset && !asset->pixelData.empty() ? int(asset->pixelData.front()) : -1;
        };
        const auto first = load(50, 0);
        oldColor = first.first;
        oldData = first.second;
        const auto second = load(190, 5);
        const auto third = load(230, 10);
        CHECK(ctx, red(oldColor) == 50 && red(oldData) == 50);
        CHECK(ctx, red(second.first) == 190 && red(second.second) == 190);
        CHECK(ctx, red(third.first) == 230 && red(third.second) == 230);
    }
    CHECK(ctx, !snapshots.FindTextureByGpuTexture(oldColor) && !snapshots.FindTextureByGpuTexture(oldData));
    device.Shutdown();
    fs::remove_all(root, ec);
}

void TestShadowQueries(test::TestContext& ctx)
{
    const auto triangle = BuildShared(MakeTriangle());
    std::vector<SceneBvhInstanceDesc> descs = {
        MakeInstance(1u, triangle, Mat4::Identity()),
        MakeInstance(2u, triangle, Mat4::Translation(Vec3{0.f, 0.f, 1.f})),
        MakeInstance(3u, triangle, Mat4::Translation(Vec3{0.f, 0.f, 2.f})) };
    descs[0].flags = collision::kSceneBvhInstanceNoShadow;
    descs[1].flags = collision::kSceneBvhInstanceDoubleSided;
    SceneBvh scene;
    scene.Update(descs);
    const auto& tlas = scene.WideTlasNodes();
    const auto& blas = scene.WideBlasNodes();
    const auto& instances = scene.WideInstances();
    const auto& tris = scene.BlasTriangles();
    const auto count = static_cast<uint32_t>(tlas.size());
    const Vec3 origin{0.25f, 0.25f, -1.f}, dir{0.f, 0.f, 1.f};
    CHECK(ctx, scene.TraceAny(origin, dir, 0.f, 1.5f));  // non-caster still occludes GI
    struct Ray { float z, dz, length, expected; };
    const Ray cases[] = {
        {-1.f, 1.f, 1.5f, -1.f}, {-1.f, 1.f, 2.f, 2.f}, {-1.f, 1.f, 5.f, 2.f},
        {3.f, -1.f, 1.5f, -1.f}, {3.f, -1.f, 3.f, 2.f}, {1.5f, 1.f, 1.f, 0.5f} };
    for (const Ray& r : cases)
    {
        const Vec3 o{0.25f, 0.25f, r.z}, d{0.f, 0.f, r.dz};
        collision::WideBvhHit hit{};
        const bool any = collision::WideBvhTraceShadow(tlas.data(), count, blas.data(), tris.data(), instances.data(),
                                                        o, d, 0.f, r.length);
        const bool closest = collision::WideBvhTraceShadowClosest(tlas.data(), count, blas.data(), tris.data(),
                                                                  instances.data(), o, d, 0.f, r.length, hit);
        CHECK_EQ(ctx, any, r.expected >= 0.f);
        CHECK_EQ(ctx, closest, any);
        if (closest)
            CHECK(ctx, std::fabs(hit.t - r.expected) < 1e-5f);
    }
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    std::vector<WarpTraceRay> rays;
    for (const Ray& r : cases)
        rays.push_back({{0.25f, 0.25f, r.z}, r.length, {0.f, 0.f, r.dz}, 0u});
    std::vector<uint32_t> result;
    if (!RunWarpTrace(ctx, tlas, blas, tris, instances, rays, result, 1))
        return;
    for (size_t i = 0u; i < rays.size(); ++i)
    {
        const float expected = cases[i].expected;
        const uint32_t* g = result.data() + i * 4u;
        CHECK_EQ(ctx, g[0] != 0xFFFFFFFFu, expected >= 0.f);
        CHECK_EQ(ctx, (g[2] & 1u) != 0u, expected >= 0.f);
        CHECK_EQ(ctx, g[3], 0u);
        float distance = 0.f;
        std::memcpy(&distance, g, sizeof(distance));
        if (expected >= 0.f)
            CHECK(ctx, std::fabs(distance - expected) < 1e-5f);
    }
#endif
}

// MakeCube's faces point inwards; this one's point outwards (a normal closed mesh).
TestMesh MakeOutwardCube(float h)
{
    TestMesh m = MakeCube(h);
    for (size_t i = 0u; i + 2u < m.indices.size(); i += 3u)
        std::swap(m.indices[i + 1u], m.indices[i + 2u]);
    return m;
}

// Contact queries (WideBvhTraceContactClosest / TraceContactClosest): casters
// only, both faces, so a closed single-sided box counts where the ray enters it.
// Shadow queries hit the same box where the ray leaves it.
void TestContactQueries(test::TestContext& ctx)
{
    const TestMesh box = MakeOutwardCube(0.5f);
    {
        // The test relies on outward faces: normal of the first triangle against the centre.
        const auto v = [&](uint32_t i) { return Vec3{ box.positions[i * 3u], box.positions[i * 3u + 1u], box.positions[i * 3u + 2u] }; };
        const Vec3 a = v(box.indices[0]), b = v(box.indices[1]), c = v(box.indices[2]);
        CHECK(ctx, Vec3::Dot(Vec3::Cross(b - a, c - a), (a + b + c) * (1.f / 3.f)) > 0.f);
    }
    const auto blas = BuildShared(box);
    std::vector<SceneBvhInstanceDesc> descs = {
        MakeInstance(1u, blas, Mat4::Identity()),                                // single-sided caster
        MakeInstance(2u, blas, Mat4::Translation(Vec3{ 0.f, 0.f, 3.f })),        // non-caster
        MakeInstance(3u, blas, Mat4::Translation(Vec3{ 0.f, 0.f, 6.f })) };      // double-sided caster
    descs[1].flags = collision::kSceneBvhInstanceNoShadow;
    descs[2].flags = collision::kSceneBvhInstanceDoubleSided;
    SceneBvh scene;
    scene.Update(descs);
    const auto& tlas = scene.WideTlasNodes();
    const auto& blasNodes = scene.WideBlasNodes();
    const auto& instances = scene.WideInstances();
    const auto& tris = scene.BlasTriangles();
    const auto count = static_cast<uint32_t>(tlas.size());

    struct Ray { float z, length, contact, shadow; };   // -1 = no hit
    const Ray cases[] = {
        { -2.0f, 10.0f, 1.5f, 2.5f },   // enters the single-sided box at -0.5, leaves at +0.5
        { -2.0f,  2.0f, 1.5f, -1.f },   // the exit lies beyond the ray: only the contact query sees it
        {  0.0f, 10.0f, 0.5f, 0.5f },   // from inside: both leave at +0.5
        {  1.0f,  4.0f, -1.f, -1.f },   // the non-caster at z 2.5..3.5 is skipped by both
        {  4.0f,  4.0f, 1.5f, 1.5f },   // double-sided: both enter at 5.5
        { -2.0f,  1.0f, -1.f, -1.f } }; // too short
    for (const Ray& r : cases)
    {
        const Vec3 o{ 0.1f, 0.2f, r.z }, d{ 0.f, 0.f, 1.f };
        collision::WideBvhHit contact{}, shadow{};
        const bool contactHit = collision::WideBvhTraceContactClosest(tlas.data(), count, blasNodes.data(), tris.data(),
                                                                      instances.data(), o, d, 0.f, r.length, contact);
        const bool shadowHit = collision::WideBvhTraceShadowClosest(tlas.data(), count, blasNodes.data(), tris.data(),
                                                                    instances.data(), o, d, 0.f, r.length, shadow);
        CHECK_EQ(ctx, contactHit, r.contact >= 0.f);
        CHECK_EQ(ctx, shadowHit, r.shadow >= 0.f);
        if (contactHit)
            CHECK(ctx, std::fabs(contact.t - r.contact) < 1e-5f);
        if (shadowHit)
            CHECK(ctx, std::fabs(shadow.t - r.shadow) < 1e-5f);
    }
    // Walls one behind the other in one BLAS, in both orders: the nearest hit
    // (penumbra width of a soft ray-traced shadow) does not depend on it. The
    // slanted wall has the nearest box, so it is tested early, but is hit at 5.16.
    uint32_t firstBehind = 0u;   // runs whose first hit was not the nearest
    for (int reversed = 0; reversed < 2; ++reversed)
    {
        constexpr uint32_t kWalls = 9u;
        TestMesh walls{};
        for (uint32_t i = 0u; i < kWalls; ++i)
        {
            const float z = float(reversed ? kWalls - i : i + 1u);
            const auto base = static_cast<uint32_t>(walls.positions.size() / 3u);
            walls.positions.insert(walls.positions.end(), { -3.f, -3.f, z, 3.f, -3.f, z, 0.f, 4.f, z });
            walls.indices.insert(walls.indices.end(), { base, base + 1u, base + 2u });
        }
        {
            const auto base = static_cast<uint32_t>(walls.positions.size() / 3u);
            walls.positions.insert(walls.positions.end(), { -3.f, -3.f, 0.2f, 3.f, -3.f, 9.8f, 0.f, 4.f, 5.f });   // z = 5 + 1.6 x
            walls.indices.insert(walls.indices.end(), { base, base + 1u, base + 2u });
        }
        SceneBvh wallScene;
        wallScene.Update(std::vector<SceneBvhInstanceDesc>{ MakeInstance(1u, BuildShared(walls), Mat4::Identity()) });
        const Vec3 o{ 0.1f, 0.2f, 0.f }, d{ 0.f, 0.f, 1.f };
        collision::WideBvhHit hit{};
        CHECK(ctx, collision::WideBvhTraceContactClosest(
            wallScene.WideTlasNodes().data(), static_cast<uint32_t>(wallScene.WideTlasNodes().size()),
            wallScene.WideBlasNodes().data(), wallScene.BlasTriangles().data(), wallScene.WideInstances().data(),
            o, d, 0.f, 20.f, hit));
        CHECK(ctx, std::fabs(hit.t - 1.f) < 1e-5f);
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
        std::vector<uint32_t> result;
        if (RunWarpTrace(ctx, wallScene.WideTlasNodes(), wallScene.WideBlasNodes(), wallScene.BlasTriangles(),
                         wallScene.WideInstances(), { { { o.x, o.y, o.z }, 20.f, { d.x, d.y, d.z }, 0u } }, result, 2))
        {
            float distance = 0.f;
            std::memcpy(&distance, result.data(), sizeof(distance));
            CHECK(ctx, std::fabs(distance - 1.f) < 1e-5f);
            CHECK_EQ(ctx, result[1], 0u);
            firstBehind += result[2] >> 1u;
        }
#endif
    }
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    CHECK(ctx, firstBehind > 0u);   // otherwise the walls prove nothing
#endif
    // The visibility query still sees the non-caster.
    CHECK(ctx, scene.TraceAny(Vec3{ 0.1f, 0.2f, 1.f }, Vec3{ 0.f, 0.f, 1.f }, 0.f, 4.f));
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    std::vector<WarpTraceRay> rays;
    for (const Ray& r : cases)
        rays.push_back({ { 0.1f, 0.2f, r.z }, r.length, { 0.f, 0.f, 1.f }, 0u });
    std::vector<uint32_t> result;
    if (!RunWarpTrace(ctx, tlas, blasNodes, tris, instances, rays, result, 2))
        return;
    for (size_t i = 0u; i < rays.size(); ++i)
    {
        const uint32_t* g = result.data() + i * 4u;
        CHECK_EQ(ctx, g[0] != 0xFFFFFFFFu, cases[i].contact >= 0.f);
        CHECK_EQ(ctx, (g[2] & 1u) != 0u, cases[i].shadow >= 0.f);   // TraceShadow (any hit)
        CHECK_EQ(ctx, g[1], 0u);   // TraceShadowBothFaces(nearest) agrees
        CHECK_EQ(ctx, g[3], 0u);
        float distance = 0.f;
        std::memcpy(&distance, g, sizeof(distance));
        if (cases[i].contact >= 0.f)
            CHECK(ctx, std::fabs(distance - cases[i].contact) < 1e-5f);
    }
#endif
}

#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
// The resolve pass of the shadow denoiser on WARP. The "world" is clip space: a
// plane z = 3 + slope * y in front of the camera, 16 x 16 pixels.
struct DenoiseResolveCase
{
    float slope = 0.f;
    float codes[4] = {};                       // of the penumbra texture, everywhere
    float historyLight[2][4] = {};             // in even and odd columns
    float historyFrames[2][4] = {};
    float historyValue[2][4] = {};
    float offset[2] = {}, previousOffset[2] = {};
    float shiftPixels = 0.f;                   // the picture moved to the left since the last frame
    const float* assumedPreviousOffset = nullptr;   // what the shader is told, if not the truth
};

// Pixel (8, 8): mask[4], then light and frames of the new history.
bool RunWarpDenoiseResolve(test::TestContext& ctx, const DenoiseResolveCase& c, float (&mask)[4], float (&light)[4],
                           float (&frames)[4])
{
    namespace sh = engine::addons::shadow;
    using Microsoft::WRL::ComPtr;
    constexpr uint32_t N = 16u;
    const auto compile = [&](const char* source, assets::ShaderStage stage, assets::CompiledShaderArtifact& out) {
        assets::ShaderAsset asset{};
        asset.debugName = "denoise_resolve_warp";
        asset.stage = stage;
        asset.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        asset.entryPoint = "main";
        asset.sourceCode = source;
        std::string error;
        const bool ok = ShaderCompiler::CompileForTarget(asset, assets::ShaderTargetProfile::DirectX11_SM5, out, &error);
        if (!ok)
            std::fprintf(stderr, "test_gi.cpp: denoise_resolve_warp: %s\n", error.c_str());
        CHECK(ctx, ok);
        return ok;
    };
    assets::CompiledShaderArtifact vsCode{}, psCode{};
    if (!compile(engine::renderer::addons::contact_shadow::ContactShadowFullscreenVsSource(), assets::ShaderStage::Vertex, vsCode) ||
        !compile(sh::kShadowDenoiseResolvePs, assets::ShaderStage::Fragment, psCode))
        return false;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> command;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &command)))
    {
        CHECK(ctx, false);
        return false;
    }
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    bool ok = SUCCEEDED(device->CreateVertexShader(vsCode.bytecode.data(), vsCode.bytecode.size(), nullptr, &vs)) &&
              SUCCEEDED(device->CreatePixelShader(psCode.bytecode.data(), psCode.bytecode.size(), nullptr, &ps));

    const Mat4 identity = Mat4::Identity();
    const float shift = c.shiftPixels * 2.f / N;
    const Mat4 previous = Mat4::Translation(Vec3{ shift, 0.f, 0.f }), previousInverse = Mat4::Translation(Vec3{ -shift, 0.f, 0.f });
    FrameConstants fc{};
    for (float* m : { fc.viewMatrix, fc.projMatrix, fc.viewProjMatrix, fc.invViewProjMatrix })
        std::memcpy(m, identity.Data(), sizeof(fc.viewMatrix));
    sh::ShadowDenoiseConstants pass{};
    std::memcpy(pass.previousViewProj, previous.Data(), sizeof(pass.previousViewProj));
    std::memcpy(pass.previousInvViewProj, previousInverse.Data(), sizeof(pass.previousInvViewProj));
    std::fill(std::begin(pass.channelAge), std::end(pass.channelAge), 20.f);
    std::copy(std::begin(c.offset), std::end(c.offset), pass.sampleOffset);
    const float* told = c.assumedPreviousOffset ? c.assumedPreviousOffset : c.previousOffset;
    std::copy(told, told + 2, pass.previousSampleOffset);
    const auto makeCb = [&](const void* data, uint32_t size, ComPtr<ID3D11Buffer>& buffer) {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = (size + 15u) & ~15u;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        std::vector<uint8_t> bytes(desc.ByteWidth, 0u);
        std::memcpy(bytes.data(), data, size);
        D3D11_SUBRESOURCE_DATA init{ bytes.data(), 0u, 0u };
        return SUCCEEDED(device->CreateBuffer(&desc, &init, &buffer));
    };
    ComPtr<ID3D11Buffer> cb0, cb3;
    ok = ok && makeCb(&fc, sizeof(fc), cb0) && makeCb(&pass, sizeof(pass), cb3);

    // Mask, penumbra, surface, history surface, history; all as float4.
    std::vector<float> texels[5];
    for (auto& t : texels)
        t.assign(size_t(N) * N * 4u, 0.f);
    // Octahedral normal of the plane, 12 bits per axis (KromPackMaskNormal).
    const float ny = -c.slope / (std::fabs(c.slope) + 1.f);
    const float packed = std::floor(0.5f * 4095.f + 0.5f) * 4096.f + std::floor((ny * 0.5f + 0.5f) * 4095.f + 0.5f);
    for (uint32_t y = 0u; y < N; ++y)
        for (uint32_t x = 0u; x < N; ++x)
        {
            const auto depth = [&](const float* offset) { return 3.f + c.slope * (1.f - (float(y) + 0.5f + offset[1]) / N * 2.f); };
            const size_t i = (size_t(y) * N + x) * 4u;
            float history = 0.f, scale = 1.f;
            for (uint32_t k = 0u; k < 4u; ++k, scale *= 64.f)
            {
                texels[0][i + k] = 1.f;
                texels[1][i + k] = c.codes[k];
                texels[4][i + k] = c.historyValue[x & 1u][k];
                history += (c.historyLight[x & 1u][k] * 8.f + c.historyFrames[x & 1u][k]) * scale;
            }
            texels[2][i] = depth(c.offset);
            texels[2][i + 1u] = packed;
            texels[3][i] = depth(c.previousOffset);
            texels[3][i + 1u] = history;
        }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = N;
    td.MipLevels = td.ArraySize = 1u;
    td.SampleDesc.Count = 1u;
    td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> textures[5], targets[3], staging;
    ComPtr<ID3D11ShaderResourceView> srvs[5];
    for (uint32_t i = 0u; i < 5u && ok; ++i)
    {
        D3D11_SUBRESOURCE_DATA init{ texels[i].data(), N * 16u, 0u };
        ok = SUCCEEDED(device->CreateTexture2D(&td, &init, &textures[i])) &&
             SUCCEEDED(device->CreateShaderResourceView(textures[i].Get(), nullptr, &srvs[i]));
    }
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11RenderTargetView> rtvs[3];
    for (uint32_t i = 0u; i < 3u && ok; ++i)
        ok = SUCCEEDED(device->CreateTexture2D(&td, nullptr, &targets[i])) &&
             SUCCEEDED(device->CreateRenderTargetView(targets[i].Get(), nullptr, &rtvs[i]));
    td.BindFlags = 0u;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ok = ok && SUCCEEDED(device->CreateTexture2D(&td, nullptr, &staging));
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    ComPtr<ID3D11RasterizerState> raster;
    ok = ok && SUCCEEDED(device->CreateRasterizerState(&rd, &raster));
    CHECK(ctx, ok);
    if (!ok)
        return false;
    const D3D11_VIEWPORT viewport{ 0.f, 0.f, float(N), float(N), 0.f, 1.f };
    ID3D11RenderTargetView* targetViews[3] = { rtvs[0].Get(), rtvs[1].Get(), rtvs[2].Get() };
    command->OMSetRenderTargets(3u, targetViews, nullptr);
    command->RSSetViewports(1u, &viewport);
    command->RSSetState(raster.Get());
    command->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    command->VSSetShader(vs.Get(), nullptr, 0u);
    command->PSSetShader(ps.Get(), nullptr, 0u);
    command->PSSetConstantBuffers(0u, 1u, cb0.GetAddressOf());
    command->PSSetConstantBuffers(3u, 1u, cb3.GetAddressOf());
    const UINT slots[5] = { TexSlots::PassSRV0, TexSlots::PassSRV1, TexSlots::PassSRV2, TexSlots::HistoryBuffer, engine::renderer::bindings::shadow::kMaskTexture };
    for (uint32_t i = 0u; i < 5u; ++i)
        command->PSSetShaderResources(slots[i], 1u, srvs[i].GetAddressOf());
    command->Draw(3u, 0u);
    const auto read = [&](uint32_t target, float (&out)[4]) {
        command->CopyResource(staging.Get(), targets[target].Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        const bool mappedOk = SUCCEEDED(command->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped));
        CHECK(ctx, mappedOk);
        if (!mappedOk)
            return;
        std::memcpy(out, static_cast<const uint8_t*>(mapped.pData) + 8u * mapped.RowPitch + 8u * 16u, sizeof(out));
        command->Unmap(staging.Get(), 0u);
    };
    float surface[4] = {};
    read(1u, mask);
    read(2u, surface);
    for (uint32_t k = 0u; k < 4u; ++k)
    {
        const uint32_t bits = (static_cast<uint32_t>(surface[1]) >> (6u * k)) & 63u;
        light[k] = float(bits >> 3u);
        frames[k] = float(bits & 7u);
    }
    return true;
}
#endif

// The history of a pixel counts per channel, only for the light that the channel
// holds there now, and from the sample position it was written at.
void TestShadowDenoiseHistoryOnWarp(test::TestContext& ctx)
{
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    float mask[4] = {}, light[4] = {}, frames[4] = {};
    const auto close = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
    // 0.985 lies within the slack around the current mask (1), so it is blended as it is.
    constexpr float kOld = 0.985f;
    // Channel 0: last frame another light. 1: the same one for long. 2: the same
    // for one frame. 3: the highest number, full packing.
    DenoiseResolveCase c{};
    const float lights[4] = { 0.f, 3.f, 0.f, 7.f }, oldLights[4] = { 1.f, 3.f, 0.f, 7.f }, oldFrames[4] = { 7.f, 7.f, 1.f, 7.f };
    for (uint32_t k = 0u; k < 4u; ++k)
    {
        c.codes[k] = lights[k] * 256.f + 1.f;
        for (uint32_t side = 0u; side < 2u; ++side)
        {
            c.historyLight[side][k] = oldLights[k];
            c.historyFrames[side][k] = oldFrames[k];
            c.historyValue[side][k] = kOld;
        }
    }
    if (!RunWarpDenoiseResolve(ctx, c, mask, light, frames))
        return;
    CHECK(ctx, close(mask[0], 1.f));
    CHECK(ctx, close(mask[1], 1.f - 0.9f * (1.f - kOld)));
    CHECK(ctx, close(mask[2], 1.f - 0.5f * (1.f - kOld)));
    CHECK(ctx, close(mask[3], 1.f - 0.9f * (1.f - kOld)));
    const float wantFrames[4] = { 1.f, 7.f, 2.f, 7.f };
    for (uint32_t k = 0u; k < 4u; ++k)
    {
        CHECK_EQ(ctx, light[k], lights[k]);
        CHECK_EQ(ctx, frames[k], wantFrames[k]);
    }

    // Between two columns that held different lights: only the one with this
    // light counts, with its full value. Channel 1 finds it in both, 2 in none.
    c = {};
    c.shiftPixels = 0.5f;
    for (uint32_t k = 0u; k < 4u; ++k)
        c.codes[k] = 2.f * 256.f + 1.f;
    for (uint32_t side = 0u; side < 2u; ++side)
        for (uint32_t k = 0u; k < 4u; ++k)
        {
            const bool same = k == 1u || (k == 0u && side == 0u) || (k == 3u && side == 1u);
            c.historyLight[side][k] = same ? 2.f : 5.f;
            c.historyFrames[side][k] = 7.f;
            c.historyValue[side][k] = same ? kOld : 0.f;
        }
    if (!RunWarpDenoiseResolve(ctx, c, mask, light, frames))
        return;
    for (const uint32_t k : { 0u, 1u, 3u })
        CHECK(ctx, close(mask[k], 1.f - 0.9f * (1.f - kOld)));
    CHECK(ctx, close(mask[2], 1.f) && frames[2] == 1.f);

    // MSAA 1 -> 4 on a steep surface, nothing moved: the history still fits ...
    c = {};
    c.slope = 2.f;
    const std::array<float, 2> four = engine::addons::shadow::ShadowMaskSampleOffset(4u);
    c.offset[0] = four[0];
    c.offset[1] = four[1];
    for (uint32_t side = 0u; side < 2u; ++side)
    {
        c.historyFrames[side][0] = 7.f;
        c.historyValue[side][0] = kOld;
    }
    c.codes[0] = 1.f;
    if (!RunWarpDenoiseResolve(ctx, c, mask, light, frames))
        return;
    CHECK(ctx, close(mask[0], 1.f - 0.9f * (1.f - kOld)));
    // ... but not if it is taken for one of the new sample position.
    c.assumedPreviousOffset = c.offset;
    if (RunWarpDenoiseResolve(ctx, c, mask, light, frames))
        CHECK(ctx, close(mask[0], 1.f));
#else
    (void)ctx;
#endif
}

#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
// Draws the contact shadow trace (ContactShadowPass.cpp) on WARP over a depth
// buffer from the test, with the scene BVH bound as the pass binds it.
// out2: per pixel (visibility, linear depth). Optionally read the five packed local masks.
bool RunWarpContactTrace(test::TestContext& ctx, const std::string& psSource, const FrameConstants& fc,
                         const renderer::addons::contact_shadow::ContactShadowPassConstants& pass,
                         const std::vector<float>& depth, uint32_t w, uint32_t h, const SceneBvh& scene,
                         std::vector<float>& out2, std::vector<uint8_t>* locals = nullptr)
{
    namespace cs = engine::renderer::addons::contact_shadow;
    const auto compile = [&](const char* source, assets::ShaderStage stage, const char* name, assets::CompiledShaderArtifact& out) {
        assets::ShaderAsset asset{};
        asset.debugName = name;
        asset.stage = stage;
        asset.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        asset.entryPoint = "main";
        asset.sourceCode = source;
        std::string error;
        const bool ok = ShaderCompiler::CompileForTarget(asset, assets::ShaderTargetProfile::DirectX11_SM5, out, &error);
        if (!ok)
            std::fprintf(stderr, "test_gi.cpp: %s: %s\n", name, error.c_str());
        CHECK(ctx, ok);
        return ok;
    };
    assets::CompiledShaderArtifact vsCode{}, psCode{};
    if (!compile(cs::ContactShadowFullscreenVsSource(), assets::ShaderStage::Vertex, "contact_warp.vs", vsCode) ||
        !compile(psSource.c_str(), assets::ShaderStage::Fragment, "contact_warp.ps", psCode))
        return false;

    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> command;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &command);
    CHECK(ctx, SUCCEEDED(hr));
    if (FAILED(hr))
        return false;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    bool ok = SUCCEEDED(device->CreateVertexShader(vsCode.bytecode.data(), vsCode.bytecode.size(), nullptr, &vs)) &&
              SUCCEEDED(device->CreatePixelShader(psCode.bytecode.data(), psCode.bytecode.size(), nullptr, &ps));

    const auto makeCb = [&](const void* data, uint32_t size, ComPtr<ID3D11Buffer>& buffer) {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = (size + 15u) & ~15u;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        std::vector<uint8_t> bytes(desc.ByteWidth, 0u);
        std::memcpy(bytes.data(), data, size);
        D3D11_SUBRESOURCE_DATA init{ bytes.data(), 0u, 0u };
        return SUCCEEDED(device->CreateBuffer(&desc, &init, &buffer));
    };
    const auto makeSrv = [&](const void* data, uint32_t count, uint32_t stride, ComPtr<ID3D11Buffer>& buffer,
                             ComPtr<ID3D11ShaderResourceView>& srv) {
        count = std::max(count, 1u);
        std::vector<uint8_t> bytes(static_cast<size_t>(count) * stride, 0u);
        if (data)
            std::memcpy(bytes.data(), data, bytes.size());
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = count * stride;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = stride;
        D3D11_SUBRESOURCE_DATA init{ bytes.data(), 0u, 0u };
        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = DXGI_FORMAT_UNKNOWN;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        srvDesc.Buffer.NumElements = count;
        return SUCCEEDED(device->CreateBuffer(&desc, &init, &buffer)) &&
               SUCCEEDED(device->CreateShaderResourceView(buffer.Get(), &srvDesc, &srv));
    };
    ComPtr<ID3D11Buffer> cb0, cb3, bvhBuffers[4];
    ComPtr<ID3D11ShaderResourceView> bvhSrv[4];
    const auto& tlas = scene.WideTlasNodes();
    const auto& blas = scene.WideBlasNodes();
    const auto& tris = scene.BlasTriangles();
    const auto& instances = scene.WideInstances();
    ok = ok && makeCb(&fc, sizeof(fc), cb0) && makeCb(&pass, sizeof(pass), cb3) &&
         makeSrv(tlas.data(), static_cast<uint32_t>(tlas.size()), sizeof(collision::Bvh4Node), bvhBuffers[0], bvhSrv[0]) &&
         makeSrv(blas.data(), static_cast<uint32_t>(blas.size()), sizeof(collision::Bvh4Node), bvhBuffers[1], bvhSrv[1]) &&
         makeSrv(tris.data(), static_cast<uint32_t>(tris.size()), sizeof(collision::BvhTriangle), bvhBuffers[2], bvhSrv[2]) &&
         makeSrv(instances.data(), static_cast<uint32_t>(instances.size()), sizeof(collision::GpuBvhInstance), bvhBuffers[3], bvhSrv[3]);

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1u;
    td.ArraySize = 1u;
    td.SampleDesc.Count = 1u;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.Format = DXGI_FORMAT_R32_FLOAT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA depthInit{ depth.data(), w * sizeof(float), 0u };
    ComPtr<ID3D11Texture2D> depthTex, target, staging;
    ComPtr<ID3D11ShaderResourceView> depthSrv;
    ComPtr<ID3D11RenderTargetView> rtv;
    ok = ok && SUCCEEDED(device->CreateTexture2D(&td, &depthInit, &depthTex)) &&
         SUCCEEDED(device->CreateShaderResourceView(depthTex.Get(), nullptr, &depthSrv));
    td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ok = ok && SUCCEEDED(device->CreateTexture2D(&td, nullptr, &target)) &&
         SUCCEEDED(device->CreateRenderTargetView(target.Get(), nullptr, &rtv));
    td.BindFlags = 0u;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ok = ok && SUCCEEDED(device->CreateTexture2D(&td, nullptr, &staging));
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    ComPtr<ID3D11RasterizerState> raster;
    ok = ok && SUCCEEDED(device->CreateRasterizerState(&rd, &raster));
    CHECK(ctx, ok);
    if (!ok)
        return false;

    const D3D11_VIEWPORT viewport{ 0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f };
    command->OMSetRenderTargets(1u, rtv.GetAddressOf(), nullptr);
    command->RSSetViewports(1u, &viewport);
    command->RSSetState(raster.Get());
    command->IASetInputLayout(nullptr);
    command->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    command->VSSetShader(vs.Get(), nullptr, 0u);
    command->PSSetShader(ps.Get(), nullptr, 0u);
    command->VSSetConstantBuffers(0u, 1u, cb0.GetAddressOf());
    command->PSSetConstantBuffers(0u, 1u, cb0.GetAddressOf());
    command->PSSetConstantBuffers(3u, 1u, cb3.GetAddressOf());
    ID3D11ShaderResourceView* bvhViews[4] = { bvhSrv[0].Get(), bvhSrv[1].Get(), bvhSrv[2].Get(), bvhSrv[3].Get() };
    command->PSSetShaderResources(0u, 4u, bvhViews);
    command->PSSetShaderResources(8u, 1u, depthSrv.GetAddressOf());
    command->Draw(3u, 0u);
    command->CopyResource(staging.Get(), target.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = command->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped);
    CHECK(ctx, SUCCEEDED(hr));
    if (FAILED(hr))
        return false;
    out2.assign(static_cast<size_t>(w) * h * 2u, 0.f);
    if (locals)
        locals->resize(static_cast<size_t>(w) * h * cs::kMaxLocalContacts);
    for (uint32_t y = 0u; y < h; ++y)
    {
        const auto* row = reinterpret_cast<const float*>(
            static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch);
        for (uint32_t x = 0; x < w; ++x)
        {
            const size_t i = static_cast<size_t>(y) * w + x;
            out2[2 * i] = row[4 * x];
            out2[2 * i + 1] = row[4 * x + 1];
            if (locals)
                for (uint32_t k = 0; k < cs::kMaxLocalContacts; ++k)
                {
                    const uint32_t bits = static_cast<uint32_t>(row[4 * x + 2 + k / 3]);
                    (*locals)[i * cs::kMaxLocalContacts + k] = static_cast<uint8_t>(bits >> (8 * (k % 3)));
                }
        }
    }
    command->Unmap(staging.Get(), 0u);
    return true;
}
#endif

// The contact shadow trace on WARP in all three modes. The camera looks down at
// the ground at 45 degrees; the sun shines from behind it. A wall behind the
// camera (out of view) is the only occluder: the depth buffer cannot see it, the
// scene BVH can. Screen space must leave the ground lit, Ray must shadow it with
// the falloff over the distance to where the ray enters the wall, and Hybrid must
// match Ray (every ray that reaches the wall leaves the screen first).
void TestContactShadowModesOnWarp(test::TestContext& ctx)
{
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    namespace cs = engine::renderer::addons::contact_shadow;
    constexpr uint32_t W = 64u, H = 64u;
    constexpr float kLength = 2.0f;
    const Vec3 eye{ 0.f, 1.f, 0.f };
    const Vec3 forward = Vec3{ 0.f, -1.f, -1.f }.Normalized();
    const Mat4 view = Mat4::LookAtRH(eye, eye + forward, Vec3{ 0.f, 1.f, 0.f });
    const Mat4 proj = Mat4::PerspectiveFovRH(60.f * 3.14159265f / 180.f, 1.f, 0.1f, 100.f);
    const Mat4 viewProj = proj * view;
    const Mat4 inv = viewProj.Inverse();
    const Vec3 L = Vec3{ 0.f, 0.3f, 1.f }.Normalized();   // towards the sun, behind the camera

    FrameConstants fc{};
    std::memcpy(fc.viewMatrix, view.Data(), sizeof(fc.viewMatrix));
    std::memcpy(fc.projMatrix, proj.Data(), sizeof(fc.projMatrix));
    std::memcpy(fc.viewProjMatrix, viewProj.Data(), sizeof(fc.viewProjMatrix));
    std::memcpy(fc.invViewProjMatrix, inv.Data(), sizeof(fc.invViewProjMatrix));
    fc.cameraPosition[0] = eye.x; fc.cameraPosition[1] = eye.y; fc.cameraPosition[2] = eye.z; fc.cameraPosition[3] = 1.f;
    fc.cameraForward[0] = forward.x; fc.cameraForward[1] = forward.y; fc.cameraForward[2] = forward.z;
    fc.screenSize[0] = static_cast<float>(W); fc.screenSize[1] = static_cast<float>(H);
    fc.screenSize[2] = 1.f / W; fc.screenSize[3] = 1.f / H;
    fc.nearPlane = 0.1f;
    fc.farPlane = 100.f;
    cs::ContactShadowFrameParams params{};
    params.lightDirWS[0] = L.x; params.lightDirWS[1] = L.y; params.lightDirWS[2] = L.z;
    params.lightIndexPlusOne = 1u;
    params.length = kLength;
    params.thickness = 0.05f;
    params.intensity = 1.f;
    params.steps = 32u;
    CHECK(ctx, WriteFrameParameterBlock(fc, cs::kContactShadowFrameParameterBlock, params));

    // Depth of the ground plane y = 0 per pixel centre (depth 0..1; 0 = sky).
    std::vector<float> depth(W * H, 0.f);
    std::vector<Vec3> ground(W * H, Vec3{});
    std::vector<bool> isGround(W * H, false);
    const auto unproject = [&](float x, float y, float z) {
        const Vec4 p = inv * Vec4{ x, y, z, 1.f };
        return Vec3{ p.x / p.w, p.y / p.w, p.z / p.w };
    };
    for (uint32_t y = 0u; y < H; ++y)
        for (uint32_t x = 0u; x < W; ++x)
        {
            const float nx = (x + 0.5f) / W * 2.f - 1.f, ny = 1.f - (y + 0.5f) / H * 2.f;
            const Vec3 n = unproject(nx, ny, 0.f), f = unproject(nx, ny, 1.f);
            const Vec3 d = f - n;
            if (d.y >= -1e-6f)
                continue;
            const float t = -n.y / d.y;
            const Vec3 P = n + d * t;
            const Vec4 clip = viewProj * Vec4{ P.x, P.y, P.z, 1.f };
            depth[y * W + x] = clip.z / clip.w;
            ground[y * W + x] = P;
            isGround[y * W + x] = true;
        }

    // Ground (20 m, facing up) and the wall behind the camera: x -5..5, y 0..0.6, z 0.1..0.6.
    TestMesh plane;
    plane.positions = { -10.f, 0.f, -10.f, 10.f, 0.f, -10.f, 10.f, 0.f, 10.f, -10.f, 0.f, 10.f };
    plane.indices = { 0u, 3u, 2u, 0u, 2u, 1u };
    std::vector<SceneBvhInstanceDesc> descs = {
        MakeInstance(1u, BuildShared(plane), Mat4::Identity()),
        MakeInstance(2u, BuildShared(MakeOutwardCube(0.5f)),
                     Mat4::TRS(Vec3{ 0.f, 0.3f, 0.35f }, Quat::Identity(), Vec3{ 10.f, 0.6f, 0.5f })) };
    SceneBvh scene;
    scene.Update(descs);
    const auto& tlas = scene.WideTlasNodes();
    const uint32_t tlasCount = static_cast<uint32_t>(tlas.size());

    // Expected visibility with the BVH ray: the shader's origin offset and falloff.
    std::vector<float> expected(W * H, 1.f);
    size_t shadowed = 0u;
    for (uint32_t i = 0u; i < W * H; ++i)
    {
        if (!isGround[i])
            continue;
        const Vec3 P = ground[i];
        const float z = Vec3::Dot(P - eye, forward);
        const Vec3 origin = P + Vec3{ 0.f, 1.f, 0.f } * (0.005f + z * 0.001f);
        collision::WideBvhHit hit{};
        if (collision::WideBvhTraceContactClosest(tlas.data(), tlasCount, scene.WideBlasNodes().data(), scene.BlasTriangles().data(),
                                                  scene.WideInstances().data(), origin, L, 0.f, kLength, hit))
        {
            const float d = std::clamp(hit.t / kLength, 0.f, 1.f);
            expected[i] = d * d * (3.f - 2.f * d);   // 1 - occlusion
            shadowed += expected[i] < 0.9f ? 1u : 0u;
        }
    }
    // The scene must test something: a good part of the visible ground lies within reach of the wall.
    CHECK(ctx, shadowed > W * H / 8u);

    struct Mode { cs::ContactShadowMode mode; bool bvh; const char* name; };
    const Mode modes[] = { { cs::ContactShadowMode::ScreenSpace, false, "screen" },
                           { cs::ContactShadowMode::Hybrid, true, "hybrid" },
                           { cs::ContactShadowMode::Ray, true, "ray" } };
    for (const Mode& m : modes)
    {
        cs::ContactShadowPassConstants pass{};
        pass.mode = static_cast<uint32_t>(m.mode);
        pass.tlasNodeCount = tlasCount;
        std::vector<float> out;
        if (!RunWarpContactTrace(ctx, cs::ContactShadowTraceSource(m.bvh, false), fc, pass, depth, W, H, scene, out))
            return;
        size_t checked = 0u, wrong = 0u, gpuShadowed = 0u;
        float maxDiff = 0.f;
        for (uint32_t y = 1u; y + 1u < H; ++y)
            for (uint32_t x = 1u; x + 1u < W; ++x)
            {
                const uint32_t i = y * W + x;
                // Pixels next to the horizon have neighbours in the sky (derivatives, slopes).
                if (!isGround[i] || !isGround[i - W] || !isGround[i + W])
                    continue;
                const float visibility = out[i * 2u];
                const float want = m.mode == cs::ContactShadowMode::ScreenSpace ? 1.f : expected[i];
                const float diff = std::fabs(visibility - want);
                maxDiff = std::max(maxDiff, diff);
                ++checked;
                wrong += diff > 0.05f ? 1u : 0u;
                gpuShadowed += visibility < 0.9f ? 1u : 0u;
            }
        std::fprintf(stdout, "  # test_gi.cpp: contact %s on WARP: %zu pixels, %zu shadowed, %zu off by > 0.05, max diff %.4f\n",
                     m.name, checked, gpuShadowed, wrong, maxDiff);
        CHECK(ctx, checked > W * H / 4u);
        CHECK_EQ(ctx, wrong, static_cast<size_t>(0u));
        if (m.mode != cs::ContactShadowMode::ScreenSpace)
            CHECK(ctx, gpuShadowed > W * H / 8u);
    }

    // An empty scene (tlasNodeCount 0) traces nothing: Ray leaves everything lit.
    cs::ContactShadowPassConstants empty{};
    empty.mode = static_cast<uint32_t>(cs::ContactShadowMode::Ray);
    std::vector<float> out;
    if (RunWarpContactTrace(ctx, cs::ContactShadowTraceSource(true, false), fc, empty, depth, W, H, scene, out))
    {
        float minVisibility = 1.f;
        for (uint32_t i = 0u; i < W * H; ++i)
            minVisibility = std::min(minVisibility, out[i * 2u]);
        CHECK(ctx, minVisibility > 0.999f);
    }

    // Hybrid with a caster the BVH lacks (a skinned mesh, say): a block in the depth
    // buffer in front of the camera, the sun beyond it, only the ground in the BVH.
    // Inside the block's box Hybrid marches and finds it like Screen; without the
    // box, or with a box elsewhere, it sees nothing there (like Ray).
    {
        const Vec3 L2 = Vec3{ 0.f, 0.3f, -1.f }.Normalized();
        const Vec3 blockMin{ -0.6f, 0.f, -1.75f }, blockMax{ 0.6f, 0.5f, -1.45f };
        FrameConstants fc2 = fc;
        cs::ContactShadowFrameParams params2 = params;
        params2.lightDirWS[0] = L2.x; params2.lightDirWS[1] = L2.y; params2.lightDirWS[2] = L2.z;
        CHECK(ctx, WriteFrameParameterBlock(fc2, cs::kContactShadowFrameParameterBlock, params2));

        std::vector<float> depth2(W * H, 0.f);
        std::vector<bool> onGround(W * H, false);
        for (uint32_t y = 0u; y < H; ++y)
            for (uint32_t x = 0u; x < W; ++x)
            {
                const float nx = (x + 0.5f) / W * 2.f - 1.f, ny = 1.f - (y + 0.5f) / H * 2.f;
                const Vec3 n = unproject(nx, ny, 0.f), f = unproject(nx, ny, 1.f);
                const Vec3 d = f - n;
                float tHit = std::numeric_limits<float>::max();
                bool hitsGround = false;
                if (d.y < -1e-6f)
                {
                    tHit = -n.y / d.y;
                    hitsGround = true;
                }
                // Slab test against the block.
                float t0 = 0.f, t1 = std::numeric_limits<float>::max();
                const float o[3] = { n.x, n.y, n.z }, dir[3] = { d.x, d.y, d.z };
                const float lo[3] = { blockMin.x, blockMin.y, blockMin.z }, hi[3] = { blockMax.x, blockMax.y, blockMax.z };
                bool inside = true;
                for (int k = 0; k < 3 && inside; ++k)
                {
                    if (std::fabs(dir[k]) < 1e-9f)
                    {
                        inside = o[k] >= lo[k] && o[k] <= hi[k];
                        continue;
                    }
                    float a = (lo[k] - o[k]) / dir[k], b = (hi[k] - o[k]) / dir[k];
                    if (a > b) std::swap(a, b);
                    t0 = std::max(t0, a);
                    t1 = std::min(t1, b);
                    inside = t0 <= t1;
                }
                if (inside && t0 < tHit)
                {
                    tHit = t0;
                    hitsGround = false;
                }
                if (tHit == std::numeric_limits<float>::max())
                    continue;
                const Vec3 P = n + d * tHit;
                const Vec4 clip = viewProj * Vec4{ P.x, P.y, P.z, 1.f };
                depth2[y * W + x] = clip.z / clip.w;
                onGround[y * W + x] = hitsGround;
            }

        // Local-only frame. A tiny range and a cone pointing away must leave their
        // own slots white, even with neighbouring point and spot contacts present.
        FrameConstants fcLocal = fc2;
        auto localSettings = params2;
        localSettings.lightIndexPlusOne = 0u;
        CHECK(ctx, WriteFrameParameterBlock(fcLocal, cs::kContactShadowFrameParameterBlock, localSettings));
        cs::LocalContactParams lights{};
        for (uint32_t k = 0; k < lights.size(); ++k)
            lights[k] = {{0.f, 3.f, -10.f, 20.f}, {0.f, 0.f, 1.f, -2.f}, k + 1u, 1.f, {}};
        lights[1].positionRange[3] = 0.1f;
        lights[2].directionOuter[3] = 0.5f;
        lights[3].directionOuter[2] = -1.f;
        lights[3].directionOuter[3] = 0.5f;
        CHECK(ctx, WriteFrameParameterBlock(fcLocal, cs::kLocalContactBlock, lights));
        std::vector<uint8_t> localMasks;
        std::vector<float> noSun;
        if (RunWarpContactTrace(ctx, cs::ContactShadowTraceSource(false, false), fcLocal, {}, depth2,
                                W, H, scene, noSun, &localMasks))
        {
            size_t hits[cs::kMaxLocalContacts]{};
            size_t sunHits = 0;
            for (size_t i = 0; i < W * H; ++i)
            {
                sunHits += noSun[2 * i] < 0.99f;
                for (uint32_t k = 0; k < lights.size(); ++k)
                    hits[k] += onGround[i] && localMasks[i * lights.size() + k] < 230;
            }
            CHECK_EQ(ctx, sunHits, size_t(0));
            CHECK(ctx, hits[0] > 0 && hits[2] > 0 && hits[4] == hits[0]);
            CHECK(ctx, hits[1] == 0 && hits[3] == 0);
        }

        TestMesh groundOnly = plane;
        std::vector<SceneBvhInstanceDesc> descs2 = { MakeInstance(1u, BuildShared(groundOnly), Mat4::Identity()) };
        SceneBvh scene2;
        scene2.Update(descs2);
        const uint32_t tlasCount2 = static_cast<uint32_t>(scene2.WideTlasNodes().size());

        const auto run = [&](bool bvh, cs::ContactShadowMode mode, const cs::ContactShadowCasterBox* boxes,
                             size_t boxCount, bool everywhere, std::vector<float>& result) {
            cs::ContactShadowPassConstants pass{};
            pass.mode = static_cast<uint32_t>(mode);
            pass.tlasNodeCount = tlasCount2;
            cs::FillContactShadowMarchBoxes(pass, boxes, boxCount, fc2.cameraPosition);
            if (everywhere)
                pass.marchBoxCount = cs::kContactShadowMarchEverywhere;
            return RunWarpContactTrace(ctx, cs::ContactShadowTraceSource(bvh, false), fc2, pass, depth2, W, H, scene2, result);
        };
        const auto shadowedGround = [&](const std::vector<float>& v) {
            size_t n = 0u;
            for (uint32_t i = 0u; i < W * H; ++i)
                n += onGround[i] && v[i * 2u] < 0.9f ? 1u : 0u;
            return n;
        };
        const auto offFrom = [&](const std::vector<float>& a, const std::vector<float>& b) {
            size_t n = 0u;
            for (uint32_t i = 0u; i < W * H; ++i)
                n += onGround[i] && std::fabs(a[i * 2u] - b[i * 2u]) > 0.02f ? 1u : 0u;
            return n;
        };

        cs::ContactShadowCasterBox block{};
        cs::ContactShadowCasterBox elsewhere{};
        const float blockLo[3] = { blockMin.x, blockMin.y, blockMin.z }, blockHi[3] = { blockMax.x, blockMax.y, blockMax.z };
        for (int k = 0; k < 3; ++k)
        {
            const float lo = blockLo[k], hi = blockHi[k];
            block.center[k] = 0.5f * (lo + hi);
            block.extents[k] = 0.5f * (hi - lo);
            elsewhere.extents[k] = 0.5f;
        }
        elsewhere.center[0] = 5.f; elsewhere.center[1] = 0.5f; elsewhere.center[2] = 5.f;

        std::vector<float> screen, hybridNone, hybridBlock, hybridElsewhere, hybridAll, ray;
        if (run(false, cs::ContactShadowMode::ScreenSpace, nullptr, 0u, false, screen) &&
            run(true, cs::ContactShadowMode::Hybrid, nullptr, 0u, false, hybridNone) &&
            run(true, cs::ContactShadowMode::Hybrid, &block, 1u, false, hybridBlock) &&
            run(true, cs::ContactShadowMode::Hybrid, &elsewhere, 1u, false, hybridElsewhere) &&
            run(true, cs::ContactShadowMode::Hybrid, nullptr, 0u, true, hybridAll) &&
            run(true, cs::ContactShadowMode::Ray, nullptr, 0u, false, ray))
        {
            const size_t screenShadowed = shadowedGround(screen);
            std::fprintf(stdout, "  # test_gi.cpp: block outside the BVH on WARP: screen %zu, hybrid without box %zu, "
                                 "with box %zu, box elsewhere %zu, everywhere %zu, ray %zu shadowed ground pixels\n",
                         screenShadowed, shadowedGround(hybridNone), shadowedGround(hybridBlock),
                         shadowedGround(hybridElsewhere), shadowedGround(hybridAll), shadowedGround(ray));
            CHECK(ctx, screenShadowed > W * H / 32u);   // the scene tests something
            CHECK_EQ(ctx, shadowedGround(hybridNone), static_cast<size_t>(0u));
            CHECK_EQ(ctx, shadowedGround(hybridElsewhere), static_cast<size_t>(0u));
            CHECK_EQ(ctx, shadowedGround(ray), static_cast<size_t>(0u));
            CHECK_EQ(ctx, offFrom(hybridAll, screen), static_cast<size_t>(0u));
            // With the box: the march runs where the ray passes the block. Screen may
            // shadow a few more pixels (rays passing just above the block land within
            // the assumed occluder depth behind its face); never fewer or darker.
            size_t darker = 0u;
            for (uint32_t i = 0u; i < W * H; ++i)
                darker += onGround[i] && hybridBlock[i * 2u] < screen[i * 2u] - 0.02f ? 1u : 0u;
            CHECK_EQ(ctx, darker, static_cast<size_t>(0u));
            CHECK(ctx, shadowedGround(hybridBlock) * 10u >= screenShadowed * 8u);
        }
    }
#else
    (void)ctx;
#endif
}

void TestSurfaceCacheTraceOnWarp(test::TestContext& ctx)
{
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    // A scene with shared BLAS, rotation, non-uniform and mirrored scale.
    const TestMesh grid = MakeGrid(24u, 4.f);
    const TestMesh cube = MakeCube(0.5f);
    const TestMesh sphere = MakeSphere(12u, 24u, 0.7f);
    const auto gridBlas = BuildShared(grid);
    const auto cubeBlas = BuildShared(cube);
    const auto sphereBlas = BuildShared(sphere);
    std::vector<SceneBvhInstanceDesc> descs;
    descs.push_back(MakeInstance(1u, gridBlas, Mat4::Identity()));
    for (uint32_t i = 0u; i < 24u; ++i)
    {
        const float x = static_cast<float>(i % 6u) * 1.4f - 3.5f;
        const float z = static_cast<float>(i / 6u) * 1.4f - 2.f;
        const Vec3 scale = (i % 5u == 0u) ? Vec3{ -1.f, 0.6f, 1.3f } : Vec3{ 1.f, 1.f + 0.1f * static_cast<float>(i % 3u), 0.8f };
        descs.push_back(MakeInstance(10u + i, (i % 2u) ? cubeBlas : sphereBlas,
            Mat4::TRS(Vec3{ x, 0.8f + 0.2f * static_cast<float>(i % 4u), z },
                      Quat::FromEulerDeg(10.f * static_cast<float>(i), 25.f * static_cast<float>(i), 5.f * static_cast<float>(i)), scale)));
    }
    SceneBvh scene;
    scene.Update(descs);

    // Rays into the scene from outside (every third one short), and upwards from
    // between the objects.
    using GpuRay = WarpTraceRay;
    std::vector<GpuRay> rays;
    std::mt19937 rng(77u);
    std::uniform_real_distribution<float> u(-1.f, 1.f);
    const std::vector<TestRay> random = MakeRays(SceneBounds(scene), 480u, 91u);
    for (size_t i = 0u; i < random.size(); ++i)
    {
        const float tMax = (i % 3u == 0u) ? 3.f : 1e30f;
        rays.push_back({ { random[i].origin.x, random[i].origin.y, random[i].origin.z }, tMax,
                         { random[i].dir.x, random[i].dir.y, random[i].dir.z }, 0u });
    }
    for (int i = 0; i < 32; ++i)
        rays.push_back({ { u(rng) * 3.f, 1.f, u(rng) * 2.f }, 1e30f, { 0.f, 1.f, 0.f }, 0u });
    const uint32_t rayCount = static_cast<uint32_t>(rays.size());

    std::vector<uint32_t> out4;
    if (!RunWarpTrace(ctx, scene.WideTlasNodes(), scene.WideBlasNodes(), scene.BlasTriangles(), scene.WideInstances(), rays, out4))
        return;
    const uint32_t* result = out4.data();

    size_t hits = 0u, mismatches = 0u, anyMismatches = 0u, overflows = 0u;
    float maxDiff = 0.f;
    for (uint32_t i = 0u; i < rayCount; ++i)
    {
        const GpuRay& r = rays[i];
        const Vec3 o{ r.o[0], r.o[1], r.o[2] };
        const Vec3 d{ r.d[0], r.d[1], r.d[2] };
        SceneRayHit cpu{};
        const bool cpuHit = scene.TraceClosest(o, d, 0.f, r.tMax, cpu);
        const bool cpuAny = scene.TraceAny(o, d, 0.f, r.tMax);
        const uint32_t* g = result + i * 4u;
        const bool gpuHit = g[0] != 0xFFFFFFFFu;
        overflows += g[3];
        hits += cpuHit ? 1u : 0u;
        if (cpuAny != ((g[2] & 1u) != 0u))
            ++anyMismatches;
        if (cpuHit != gpuHit)
        {
            ++mismatches;
            continue;
        }
        if (!cpuHit)
            continue;
        float gpuT = 0.f;
        std::memcpy(&gpuT, &g[0], sizeof(gpuT));
        const float diff = std::fabs(gpuT - cpu.distance);
        maxDiff = std::max(maxDiff, diff);
        if (diff > 1e-3f * std::max(1.f, cpu.distance) || (g[1] != cpu.entity && diff > 1e-4f))
            ++mismatches;
    }
    std::fprintf(stdout, "  # test_gi.cpp: WARP trace: %u rays, %zu hits, %zu closest mismatches, %zu any mismatches, max |dt| %.6f\n",
                 rayCount, hits, mismatches, anyMismatches, maxDiff);
    CHECK(ctx, hits > rayCount / 4u);
    CHECK(ctx, mismatches * 200u <= rayCount);      // at most 0.5 % (grazing edges, float order)
    CHECK(ctx, anyMismatches * 200u <= rayCount);
    CHECK_EQ(ctx, overflows, static_cast<size_t>(0u));
#else
    (void)ctx;
    std::fprintf(stdout, "  # test_gi.cpp: no DX11 backend, WARP trace skipped\n");
#endif
}

// Keep different lanes at different hierarchy depths. A ray that misses
// the near meshes must resume TLAS traversal with the world-space ray.
// Every other decoy is shadow-only, so skipped leaves must also restore it.
void TestSurfaceCacheMixedTraversal(test::TestContext& ctx)
{
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    constexpr uint32_t depth = 64u;
    auto s = MakeDeepBvhScene(depth, collision::kWideTlasOptions, collision::kWideBlasOptions);
    for (uint32_t j = 1u; j < depth; j += 2u)
        s.instances[j].flags |= collision::kSceneBvhInstanceShadowOnly;
    std::vector<WarpTraceRay> rays;
    for (uint32_t j = 0u; j < 32u; ++j)
    {
        rays.push_back({ { -0.5f, -0.5f, -1.f }, 1e30f, { 0.f, 0.f, 1.f }, 0u });
        rays.push_back({ {  0.5f,  0.5f, -1.f }, 1e30f, { 0.f, 0.f, 1.f }, 0u });
        rays.push_back({ {  0.5f,  0.5f, -1.f }, 5000.f, { 0.f, 0.f, 1.f }, 0u });
        rays.push_back({ { -0.5f, -0.5f, 550.f }, 1e30f, { 0.f, 0.f, -1.f }, 0u });
    }
    std::vector<uint32_t> result;
    if (!RunWarpTrace(ctx, s.tlas, s.blas, s.triangles, s.instances, rays, result))
        return;
    // The nearest decoy at z=106.25 is shadow-only. Next is z=112.5.
    const uint32_t entity[] = { depth - 2u, depth, 0xffffffffu, 0u };
    const float distance[] = { 113.5f, 5001.f, 0.f, 50.f };
    for (size_t i = 0; i < rays.size(); ++i)
    {
        const auto* hit = result.data() + 4u * i;
        CHECK_EQ(ctx, hit[1], entity[i % 4u]);
        CHECK_EQ(ctx, hit[2], i % 4u == 2u ? 0u : 1u);
        CHECK_EQ(ctx, hit[3], 0u);
        if (i % 4u == 2u)
            CHECK_EQ(ctx, hit[0], 0xffffffffu);
        else
        {
            float t = 0.f;
            std::memcpy(&t, hit, sizeof(t));
            CHECK(ctx, std::fabs(t - distance[i % 4u]) < 0.001f);
        }
    }
#else
    (void)ctx;
#endif
}

// The deep chains of TestWideBvhDeepTreesKeepHits on the GPU traversal: the
// shader has the same stack (KROM_BVH4_STACK_SIZE) and must find the target in
// the farthest leaf without an overflow.
void TestWideBvhDeepTreesOnWarp(test::TestContext& ctx)
{
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    for (const uint32_t depth : { 60u, 2000u })
    {
        const DeepBvhScene s = MakeDeepBvhScene(depth, collision::kWideTlasOptions, collision::kWideBlasOptions);
        const std::vector<WarpTraceRay> rays{
            { { 0.5f, 0.5f, -1.f }, 1e30f, { 0.f, 0.f, 1.f }, 0u },   // target in the farthest leaf
            { { 1.5f, 1.5f, -1.f }, 1e30f, { 0.f, 0.f, 1.f }, 0u },   // misses everything
        };
        std::vector<uint32_t> out4;
        if (!RunWarpTrace(ctx, s.tlas, s.blas, s.triangles, s.instances, rays, out4))
            return;
        float t = 0.f;
        std::memcpy(&t, &out4[0], sizeof(t));
        CHECK(ctx, out4[0] != 0xFFFFFFFFu);
        CHECK(ctx, std::fabs(t - 5001.f) < 1e-2f);
        CHECK_EQ(ctx, out4[1], depth);   // entity of the deep instance
        CHECK_EQ(ctx, out4[2], 1u);
        CHECK_EQ(ctx, out4[3], 0u);
        CHECK_EQ(ctx, out4[4], 0xFFFFFFFFu);
        CHECK_EQ(ctx, out4[6], 0u);
        CHECK_EQ(ctx, out4[7], 0u);
    }
    // Trees of KROM's own builders (TestWideBvhStaggeredBuildsKeepHits) through the shader.
    for (const uint32_t instanceCount : { 1u, 40u })
    {
        const TestMesh mesh = MakeStaggeredMesh(instanceCount == 1u ? 256u : 139u, instanceCount == 1u ? 1.08f : 1.06f);
        const auto blas = BuildShared(mesh);
        SceneBvh scene;
        scene.Update(instanceCount == 1u ? std::vector<SceneBvhInstanceDesc>{ MakeInstance(1u, blas, Mat4::Identity()) }
                                         : MakeStaggeredInstances(blas, instanceCount));
        std::vector<WarpTraceRay> rays;
        for (const TestRay& r : MakeStaggeredRays(600u, 23u))
            rays.push_back({ { r.origin.x, r.origin.y, r.origin.z }, 1e30f, { r.dir.x, r.dir.y, r.dir.z }, 0u });
        std::vector<uint32_t> out4;
        if (!RunWarpTrace(ctx, scene.WideTlasNodes(), scene.WideBlasNodes(), scene.BlasTriangles(), scene.WideInstances(), rays, out4))
            return;
        const uint32_t trianglesPerInstance = static_cast<uint32_t>(blas->Triangles().size());
        size_t mismatches = 0u, hits = 0u, overflows = 0u;
        for (size_t i = 0u; i < rays.size(); ++i)
        {
            const Vec3 o{ rays[i].o[0], rays[i].o[1], rays[i].o[2] }, d{ rays[i].d[0], rays[i].d[1], rays[i].d[2] };
            const float ref = BruteForceWide(scene.WideInstances(), scene.BlasTriangles(), trianglesPerInstance, o, d);
            const uint32_t* g = out4.data() + i * 4u;
            overflows += g[3];
            hits += ref >= 0.f ? 1u : 0u;
            float t = 0.f;
            std::memcpy(&t, &g[0], sizeof(t));
            const bool gpuHit = g[0] != 0xFFFFFFFFu;
            if (gpuHit != (ref >= 0.f) || (gpuHit && std::fabs(t - ref) > 1e-3f * std::max(1.f, ref)) || ((g[2] & 1u) != 0u) != (ref >= 0.f))
                ++mismatches;
        }
        std::fprintf(stdout, "  # test_gi.cpp: WARP staggered, %u instance(s): %zu rays, %zu hits, %zu mismatches, %zu overflows\n",
                     instanceCount, rays.size(), hits, mismatches, overflows);
        CHECK(ctx, hits > 20u);
        CHECK_EQ(ctx, mismatches, static_cast<size_t>(0u));
        CHECK_EQ(ctx, overflows, static_cast<size_t>(0u));
    }
#else
    (void)ctx;
    std::fprintf(stdout, "  # test_gi.cpp: no DX11 backend, WARP deep trace skipped\n");
#endif
}

// The emitter selection of shaders/radiance_cascades.hlsl on WARP (RC_EMITTER_POWER,
// RC_EMITTER_SELECT with its key levels, RC_EMITTERS, RC_EMITTER_SORT, in the order
// of TraceProbes): the strongest RC_MAX_EMITTERS, the class at the limit filled up by
// strength within the class and then by instance index, the list in instance order,
// and the same list on every run (WARP runs the threads in a different order).
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
struct EmitterCase
{
    const char* name;
    std::vector<float> glow;            // emission per instance (grey); 0 = does not glow
    std::vector<uint32_t> expected;     // instance indices, ascending
};

// Returns false if the GPU part failed (already reported).
bool RunEmitterSelectionOnWarp(test::TestContext& ctx, ID3D11Device* device, ID3D11DeviceContext* command,
                               ID3D11ComputeShader* const kernels[4], const std::vector<float>& glow,
                               std::vector<uint32_t>& outList, uint32_t& outCount)
{
    using Microsoft::WRL::ComPtr;
    namespace rc = engine::renderer::addons::radiance_cascades;
    namespace sc = engine::renderer::addons::surface_cache;
    using Res = rc::RadianceCascadesResources;
    const uint32_t n = static_cast<uint32_t>(glow.size());
    // TLAS: flat leaf nodes, the instances in reverse order over the slots (so slot
    // order and index order differ), one empty slot at the start of each node.
    std::vector<collision::Bvh4Node> tlas((n + 2u) / 3u);
    for (uint32_t i = 0u; i < n; ++i)
    {
        const uint32_t k = n - 1u - i;              // k-th used slot
        collision::Bvh4Node& node = tlas[k / 3u];
        const uint32_t slot = 1u + k % 3u;
        node.child[slot] = i;
        node.count[slot] = 1u;
        node.maxX[slot] = node.maxY[slot] = node.maxZ[slot] = 1.f;
    }
    // One BLAS: a unit box (area 6).
    std::vector<collision::Bvh4Node> blas(1u);
    blas[0].minX[0] = blas[0].minY[0] = blas[0].minZ[0] = -0.5f;
    blas[0].maxX[0] = blas[0].maxY[0] = blas[0].maxZ[0] = 0.5f;
    blas[0].child[0] = 0u;
    blas[0].count[0] = 1u;
    // All at the same point 10 m in front of the camera: the strength differs only by glow.
    std::vector<collision::GpuBvhInstance> instances(n);
    std::vector<float> materials(static_cast<size_t>(n) * 8u, 0.f);
    for (uint32_t i = 0u; i < n; ++i)
    {
        collision::GpuBvhInstance& inst = instances[i];
        const float rows[12] = { 1.f, 0.f, 0.f, 0.f,  0.f, 1.f, 0.f, 0.f,  0.f, 0.f, 1.f, 10.f };
        const float inverse[12] = { 1.f, 0.f, 0.f, 0.f,  0.f, 1.f, 0.f, 0.f,  0.f, 0.f, 1.f, -10.f };
        std::copy(std::begin(rows), std::end(rows), inst.objectToWorld);
        std::copy(std::begin(inverse), std::end(inverse), inst.worldToObject);
        inst.materialId = i;
        inst.entity = i;
        materials[i * 8u + 0u] = materials[i * 8u + 1u] = materials[i * 8u + 2u] = 0.5f;   // albedo
        materials[i * 8u + 4u] = materials[i * 8u + 5u] = materials[i * 8u + 6u] = glow[i];   // emission
    }
    const auto makeSrv = [&](const void* data, uint32_t count, uint32_t stride, ComPtr<ID3D11Buffer>& buffer,
                             ComPtr<ID3D11ShaderResourceView>& srv)
    {
        count = std::max(count, 1u);
        std::vector<uint8_t> zero(static_cast<size_t>(count) * stride, 0u);
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = count * stride;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = stride;
        D3D11_SUBRESOURCE_DATA init{ data ? data : zero.data(), 0u, 0u };
        bool ok = SUCCEEDED(device->CreateBuffer(&desc, &init, &buffer));
        D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
        srvDesc.Format = DXGI_FORMAT_UNKNOWN;
        srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        srvDesc.Buffer.NumElements = count;
        return ok && SUCCEEDED(device->CreateShaderResourceView(buffer.Get(), &srvDesc, &srv));
    };
    rc::RadianceCascadesConstants params{};   // camera at the origin
    ComPtr<ID3D11Buffer> buffers[5];
    ComPtr<ID3D11ShaderResourceView> srvs[5];
    bool ok = makeSrv(tlas.data(), static_cast<uint32_t>(tlas.size()), sizeof(collision::Bvh4Node), buffers[0], srvs[0]) &&
              makeSrv(blas.data(), 1u, sizeof(collision::Bvh4Node), buffers[1], srvs[1]) &&
              makeSrv(instances.data(), n, sizeof(collision::GpuBvhInstance), buffers[2], srvs[2]) &&
              makeSrv(&params, 1u, sizeof(params), buffers[3], srvs[3]) &&
              makeSrv(materials.data(), n * 2u, 16u, buffers[4], srvs[4]);
    // The work buffer of the shader: up to the key histograms (RC_EMITTER_KEY_HISTOGRAM).
    const uint32_t countWord = 16u + 4u * Res::kSlots;          // RC_EMITTER_COUNT
    const uint32_t listWord = countWord + 1u;                   // RC_EMITTER_LIST
    const uint32_t workWords = listWord + 64u * 17u + 256u + 6u + 5u * 256u;
    const std::vector<uint32_t> zeroWork(workWords, 0u);
    D3D11_BUFFER_DESC workDesc{};
    workDesc.ByteWidth = workWords * 4u;
    workDesc.Usage = D3D11_USAGE_DEFAULT;
    workDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    workDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    workDesc.StructureByteStride = 4u;
    D3D11_SUBRESOURCE_DATA workInit{ zeroWork.data(), 0u, 0u };
    D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
    uavDesc.Format = DXGI_FORMAT_UNKNOWN;
    uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uavDesc.Buffer.NumElements = workWords;
    D3D11_BUFFER_DESC stagingDesc{};
    stagingDesc.ByteWidth = workWords * 4u;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sc::SurfaceCacheConstants constants{};
    constants.tlasNodeCount = static_cast<uint32_t>(tlas.size());
    constants.materialCount = n;
    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(constants);
    cbDesc.Usage = D3D11_USAGE_DEFAULT;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA cbInit{ &constants, 0u, 0u };
    ComPtr<ID3D11Buffer> work, staging, cb;
    ComPtr<ID3D11UnorderedAccessView> uav;
    ok = ok && SUCCEEDED(device->CreateBuffer(&workDesc, &workInit, &work)) &&
         SUCCEEDED(device->CreateUnorderedAccessView(work.Get(), &uavDesc, &uav)) &&
         SUCCEEDED(device->CreateBuffer(&stagingDesc, nullptr, &staging)) &&
         SUCCEEDED(device->CreateBuffer(&cbDesc, &cbInit, &cb));
    CHECK(ctx, ok);
    if (!ok)
        return false;

    ID3D11ShaderResourceView* views[11] = {};
    views[0] = srvs[0].Get(); views[1] = srvs[1].Get(); views[3] = srvs[2].Get();
    views[7] = srvs[3].Get(); views[10] = srvs[4].Get();
    ID3D11UnorderedAccessView* uavs[2] = { nullptr, uav.Get() };
    ID3D11Buffer* cbs[4] = { nullptr, nullptr, nullptr, cb.Get() };
    command->CSSetShaderResources(0u, 11u, views);
    command->CSSetUnorderedAccessViews(0u, 2u, uavs, nullptr);
    command->CSSetConstantBuffers(0u, 4u, cbs);
    const uint32_t leafGroups = std::max((static_cast<uint32_t>(tlas.size()) * 4u + 63u) / 64u, 1u);
    const auto run = [&](uint32_t kernel, uint32_t cascade, uint32_t groups)
    {
        params.cascade = cascade;
        command->UpdateSubresource(buffers[3].Get(), 0u, nullptr, &params, 0u, 0u);
        command->CSSetShader(kernels[kernel], nullptr, 0u);
        command->Dispatch(groups, 1u, 1u);
    };
    // As TraceProbes (RadianceCascadesFeature.cpp).
    run(0u, 0u, leafGroups);
    run(1u, 0u, 1u);
    const uint32_t keyLevels = 1u + rc::RadianceCascadesEmitterIndexLevels(static_cast<uint32_t>(tlas.size()));
    for (uint32_t level = 0u; level < keyLevels; ++level)
    {
        run(0u, 1u + level, leafGroups);
        run(1u, 1u + level, 1u);
    }
    run(2u, 0u, leafGroups);
    run(3u, 0u, 1u);
    command->CopyResource(staging.Get(), work.Get());
    ID3D11UnorderedAccessView* noUav[2] = {};
    command->CSSetUnorderedAccessViews(0u, 2u, noUav, nullptr);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    CHECK(ctx, SUCCEEDED(command->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)));
    if (!mapped.pData)
        return false;
    const uint32_t* words = static_cast<const uint32_t*>(mapped.pData);
    outCount = words[countWord];
    outList.clear();
    for (uint32_t e = 0u; e < std::min(outCount, 64u); ++e)
    {
        const uint32_t instance = words[listWord + e * 17u];
        outList.push_back(instance);
        // The entry is that instance's: its glow.
        float emission = 0.f;
        std::memcpy(&emission, &words[listWord + e * 17u + 1u], sizeof(emission));
        CHECK(ctx, instance < n && emission == glow[instance]);
    }
    command->Unmap(staging.Get(), 0u);
    return true;
}
#endif

void TestEmitterSelectionOnWarp(test::TestContext& ctx)
{
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    using Microsoft::WRL::ComPtr;
    namespace rc = engine::renderer::addons::radiance_cascades;
    using Res = rc::RadianceCascadesResources;
    const uint32_t kernelIds[4] = { Res::kEmitterPower, Res::kEmitterSelect, Res::kEmitters, Res::kEmitterSort };
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> command;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                   D3D11_SDK_VERSION, &device, nullptr, &command);
    CHECK(ctx, SUCCEEDED(hr));
    if (FAILED(hr))
        return;
    ComPtr<ID3D11ComputeShader> shaders[4];
    for (uint32_t k = 0u; k < 4u; ++k)
    {
        assets::ShaderAsset cs{};
        cs.debugName = rc::kRadianceCascadesKernelNames[kernelIds[k]];
        cs.stage = assets::ShaderStage::Compute;
        cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        cs.entryPoint = "main";
        cs.sourceCode = rc::kRadianceCascadesKernelHlsl[kernelIds[k]];
        assets::CompiledShaderArtifact compiled{};
        std::string error;
        const bool compiledOk = ShaderCompiler::CompileForTarget(cs, assets::ShaderTargetProfile::DirectX11_SM5, compiled, &error);
        if (!compiledOk)
            std::fprintf(stderr, "test_gi.cpp: %s: %s\n", cs.debugName.c_str(), error.c_str());
        CHECK(ctx, compiledOk);
        if (!compiledOk)
            return;
        CHECK(ctx, SUCCEEDED(device->CreateComputeShader(compiled.bytecode.data(), compiled.bytecode.size(), nullptr, &shaders[k])));
        if (!shaders[k])
            return;
    }
    ID3D11ComputeShader* const kernels[4] = { shaders[0].Get(), shaders[1].Get(), shaders[2].Get(), shaders[3].Get() };

    const auto range = [](uint32_t first, uint32_t end)
    {
        std::vector<uint32_t> v;
        for (uint32_t i = first; i < end; ++i)
            v.push_back(i);
        return v;
    };
    std::vector<EmitterCase> cases;
    {
        // 65 of the same strength: the 64 smallest indices.
        cases.push_back({ "65 equal", std::vector<float>(65u, 1.f), range(0u, 64u) });
    }
    {
        // A strong lamp (the last index) and 64 weaker equal ones: the strong one and
        // 63 of the others, not the strong one alone.
        std::vector<float> glow(65u, 1.f);
        glow[64] = 100.f;
        std::vector<uint32_t> expected = range(0u, 63u);
        expected.push_back(64u);
        cases.push_back({ "1 strong + 64 weak", glow, expected });
    }
    {
        // 64 of strength 1 and one of 1.01 (the same quarter octave): the strongest is in.
        std::vector<float> glow(65u, 1.f);
        glow[64] = 1.01f;
        std::vector<uint32_t> expected = range(0u, 63u);
        expected.push_back(64u);
        cases.push_back({ "64 x 1 + 1 x 1.01", glow, expected });
    }
    {
        // 30 strong, 50 equal weaker, some dark ones between: 30 + the 34 smallest of the 50.
        std::vector<float> glow;
        std::vector<uint32_t> expected;
        for (uint32_t i = 0u; i < 90u; ++i)
        {
            const float g = i % 9u == 4u ? 0.f : (i < 34u ? 8.f : 1.f);
            glow.push_back(g);
        }
        uint32_t weakTaken = 0u;
        uint32_t strong = 0u;
        for (uint32_t i = 0u; i < 90u; ++i)
            strong += glow[i] == 8.f ? 1u : 0u;
        for (uint32_t i = 0u; i < 90u; ++i)
        {
            if (glow[i] == 8.f)
                expected.push_back(i);
            else if (glow[i] == 1.f && weakTaken < 64u - strong)
            {
                expected.push_back(i);
                ++weakTaken;
            }
        }
        std::sort(expected.begin(), expected.end());
        cases.push_back({ "strong class + part of the next", glow, expected });
    }
    {
        // Fewer than 64, one far weaker than a thousandth of the strongest: left out.
        std::vector<float> glow(11u, 20.f);
        glow[5] = 2e-3f;   // above RC_EMITTER_MIN_LUMA, 2^-13 of the others
        std::vector<uint32_t> expected = range(0u, 11u);
        expected.erase(expected.begin() + 5);
        cases.push_back({ "10 + 1 out of range", glow, expected });
    }
    {
        // 400 equal: more than 256 leaf slots, two index bytes in the key.
        cases.push_back({ "400 equal", std::vector<float>(400u, 1.f), range(0u, 64u) });
    }

    for (const EmitterCase& c : cases)
    {
        std::vector<uint32_t> first;
        bool same = true, right = true;
        uint32_t count = 0u;
        for (uint32_t run = 0u; run < 12u; ++run)
        {
            std::vector<uint32_t> list;
            if (!RunEmitterSelectionOnWarp(ctx, device.Get(), command.Get(), kernels, c.glow, list, count))
                return;
            if (run == 0u)
                first = list;
            same = same && list == first;
            right = right && list == c.expected && count == c.expected.size();
        }
        std::fprintf(stdout, "  # test_gi.cpp: emitters on WARP, %s: %zu listed (count %u), %s, %s\n", c.name, first.size(), count,
                     right ? "as expected" : "NOT as expected", same ? "same every run" : "DIFFERS between runs");
        CHECK(ctx, same);
        CHECK(ctx, right);
    }
#else
    (void)ctx;
    std::fprintf(stdout, "  # test_gi.cpp: no DX11 backend, WARP emitter selection skipped\n");
#endif
}

// =============================================================================
// Package 3: radiance cache
// =============================================================================

// Furnace test of the radiance cache kernels on WARP: a closed box, every wall
// with albedo a = 0.5 and emission 1. The radiance inside is L = 1 / (1 - a) = 2
// everywhere, so every cell must settle at E = pi * L = 2 pi. The camera turns
// through the six axis directions so all walls are registered.
// rayBudget below the cell count: every frame only a rotating share of the
// cells gets a ray (one each); a short history keeps the run short.
// fixedCamera: the camera always looks along +x; the wall behind it (x = -2)
// is never on screen and gets its cells from the cache rays that hit it
// (pending list, package 4).
// emission 0 with a bright far field (ambient): a dark closed room under a
// bright sky; every cell must go to 0, the sky must not leak in.
// rayLength > 0: the cache rays end there. Rays that end inside the closed box
// (walls 1.8 to 3.5 m from the cells) must not take the sky either.
// outside: the camera looks at the box from outside. Its faces see nothing but
// the far field, so every cell must settle at E = pi * ambient, also with a
// ray length (the ray that ends is free all the way: it sees the sky).
void RunSurfaceCacheFurnace(test::TestContext& ctx, uint32_t rayBudget, uint32_t maxSamples, const char* label,
                            bool fixedCamera = false, float emission = 1.f, float ambient = 0.f,
                            float rayLength = 0.f, bool outside = false)
{
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    namespace sc = engine::renderer::addons::surface_cache;
    const TestMesh cube = MakeCube(1.f);
    std::vector<SceneBvhInstanceDesc> descs;
    descs.push_back(MakeInstance(1u, BuildShared(cube), Mat4::Scaling(Vec3{ 2.f, 2.f, 2.f })));
    SceneBvh scene;
    scene.Update(descs);
    CHECK(ctx, scene.InstanceCount() == 1u);

    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> command;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                   D3D11_SDK_VERSION, &device, nullptr, &command);
    CHECK(ctx, SUCCEEDED(hr));
    if (FAILED(hr))
        return;

    // The kernels of the add-on, compiled with FXC.
    using Kernels = sc::SurfaceCacheGpuResources;
    enum { kBegin = 0, kRegister, kTrace, kResolve, kAge, kMaterial, kPending,
           kRelight = Kernels::kPendingRelight, kKernels = kRelight + 1 };
    ComPtr<ID3D11ComputeShader> kernels[kKernels];
    for (int k = 0; k < kKernels; ++k)
    {
        if (k == kMaterial || (k > kPending && (k != kRelight || !fixedCamera)))
            continue;
        assets::ShaderAsset cs{};
        cs.debugName = sc::kCacheKernelNames[k];
        cs.stage = assets::ShaderStage::Compute;
        cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        cs.entryPoint = "main";
        cs.sourceCode = sc::kCacheKernelHlsl[k];
        assets::CompiledShaderArtifact compiled{};
        std::string error;
        const bool ok = ShaderCompiler::CompileForTarget(cs, assets::ShaderTargetProfile::DirectX11_SM5, compiled, &error);
        if (!ok)
            std::fprintf(stderr, "test_gi.cpp: %s: %s\n", sc::kCacheKernelNames[k], error.c_str());
        CHECK(ctx, ok);
        if (!ok)
            return;
        CHECK(ctx, SUCCEEDED(device->CreateComputeShader(compiled.bytecode.data(), compiled.bytecode.size(), nullptr, &kernels[k])));
    }

    const auto makeBuffer = [&](const void* data, uint32_t count, uint32_t stride, bool uav, ComPtr<ID3D11Buffer>& buffer,
                                ComPtr<ID3D11ShaderResourceView>* srv, ComPtr<ID3D11UnorderedAccessView>* view)
    {
        count = std::max(count, 1u);
        std::vector<uint8_t> zero(static_cast<size_t>(count) * stride, 0u);
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = count * stride;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0u);
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = stride;
        D3D11_SUBRESOURCE_DATA init{ data ? data : zero.data(), 0u, 0u };
        bool ok = SUCCEEDED(device->CreateBuffer(&desc, &init, &buffer));
        if (ok && srv)
        {
            D3D11_SHADER_RESOURCE_VIEW_DESC d{};
            d.Format = DXGI_FORMAT_UNKNOWN;
            d.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            d.Buffer.NumElements = count;
            ok = SUCCEEDED(device->CreateShaderResourceView(buffer.Get(), &d, srv->GetAddressOf()));
        }
        if (ok && view)
        {
            D3D11_UNORDERED_ACCESS_VIEW_DESC d{};
            d.Format = DXGI_FORMAT_UNKNOWN;
            d.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            d.Buffer.NumElements = count;
            ok = SUCCEEDED(device->CreateUnorderedAccessView(buffer.Get(), &d, view->GetAddressOf()));
        }
        return ok;
    };

    // Leave room for the look-around hit records in the fixed-camera case.
    // The small grids in the other tests also exercise the fallback.
    const bool checkAnchor = fixedCamera && !outside && emission > 0.f && rayBudget == 16384u;
    const uint32_t kCapacity = checkAnchor ? 1u << 16u : 1u << 14u;
    const float materials[8] = { 0.5f, 0.5f, 0.5f, 1.f, emission, emission, emission, 0.f };   // albedo, emission
    const float dirtyBox[12] = {};   // one box: three float4
    // As the add-on uploads them: material id = index into the material table.
    std::vector<collision::GpuBvhInstance> instances = scene.WideInstances();
    for (collision::GpuBvhInstance& instance : instances)
        instance.materialId = 0u;
    ComPtr<ID3D11Buffer> sceneBuffers[6];
    ComPtr<ID3D11ShaderResourceView> sceneViews[6];
    bool ok = makeBuffer(scene.WideTlasNodes().data(), static_cast<uint32_t>(scene.WideTlasNodes().size()), sizeof(collision::Bvh4Node), false, sceneBuffers[0], &sceneViews[0], nullptr) &&
              makeBuffer(scene.WideBlasNodes().data(), static_cast<uint32_t>(scene.WideBlasNodes().size()), sizeof(collision::Bvh4Node), false, sceneBuffers[1], &sceneViews[1], nullptr) &&
              makeBuffer(scene.BlasTriangles().data(), static_cast<uint32_t>(scene.BlasTriangles().size()), sizeof(collision::BvhTriangle), false, sceneBuffers[2], &sceneViews[2], nullptr) &&
              makeBuffer(instances.data(), static_cast<uint32_t>(instances.size()), sizeof(collision::GpuBvhInstance), false, sceneBuffers[3], &sceneViews[3], nullptr) &&
              makeBuffer(materials, 2u, 16u, false, sceneBuffers[4], &sceneViews[4], nullptr) &&
              makeBuffer(dirtyBox, 3u, 16u, false, sceneBuffers[5], &sceneViews[5], nullptr);
    // u0 keys, u1 cellA, u2 cellB, u3 cellFrame, u4 accum, u5 active list, u6 counters, u7 pending
    // (sizes as EnsureGrid in SurfaceCachePass.cpp: accum holds SC_ACCUM_WORDS words per slot)
    const uint32_t gridCounts[8] = { kCapacity, kCapacity, kCapacity, kCapacity, kCapacity * sc::SurfaceCacheGrid::kAccumWords, kCapacity,
                                     sc::SurfaceCacheGrid::kCounterWords, kCapacity };
    const uint32_t gridStrides[8] = { 4u, 16u, 16u, 4u, 4u, 4u, 4u, 4u };
    ComPtr<ID3D11Buffer> grid[8];
    ComPtr<ID3D11UnorderedAccessView> gridViews[8];
    for (int i = 0; i < 8 && ok; ++i)
        ok = makeBuffer(nullptr, gridCounts[i], gridStrides[i], true, grid[i], nullptr, &gridViews[i]);
    CHECK(ctx, ok);
    if (!ok)
        return;

    const auto makeConstants = [&](uint32_t bytes, ComPtr<ID3D11Buffer>& buffer)
    {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = (bytes + 15u) & ~15u;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        return SUCCEEDED(device->CreateBuffer(&desc, nullptr, &buffer));
    };
    ComPtr<ID3D11Buffer> perFrame, params;
    ok = makeConstants(sizeof(FrameConstants), perFrame) && makeConstants(sizeof(sc::SurfaceCacheConstants), params);
    CHECK(ctx, ok);
    if (!ok)
        return;

    constexpr uint32_t kSize = 128u;
    sc::SurfaceCacheConstants c{};
    c.capacityMask = kCapacity - 1u;
    c.rayBudget = rayBudget;
    c.tlasNodeCount = static_cast<uint32_t>(scene.WideTlasNodes().size());
    c.cellSize = 0.5f;
    c.levelDistance = 8.f;
    c.rayLength = rayLength;
    c.maxRaysPerCell = 16u;
    c.viewportWidth = kSize;
    c.viewportHeight = kSize;
    c.registerStep = 4u;
    c.maxAge = 1000u;
    c.flags = 0u;              // no IBL, no probes, no shadow map: the far field is the ambient colour * pi
    c.maxSamples = maxSamples;
    c.materialCount = 1u;

    ID3D11ShaderResourceView* srvs[12] = { sceneViews[0].Get(), sceneViews[1].Get(), sceneViews[2].Get(), sceneViews[3].Get() };
    srvs[10] = sceneViews[4].Get();
    srvs[11] = sceneViews[5].Get();
    ID3D11UnorderedAccessView* uavs[8] = {};
    for (int i = 0; i < 8; ++i)
        uavs[i] = gridViews[i].Get();
    command->CSSetShaderResources(0u, 12u, srvs);
    command->CSSetUnorderedAccessViews(0u, 8u, uavs, nullptr);
    ID3D11Buffer* cb0 = perFrame.Get();
    ID3D11Buffer* cb3 = params.Get();
    command->CSSetConstantBuffers(0u, 1u, &cb0);
    command->CSSetConstantBuffers(3u, 1u, &cb3);

    const Vec3 directions[6] = { { 1.f, 0.f, 0.f }, { -1.f, 0.f, 0.f }, { 0.f, 0.f, 1.f },
                                 { 0.f, 0.f, -1.f }, { 0.f, 1.f, 0.f }, { 0.f, -1.f, 0.f } };
    const Mat4 proj = Mat4::PerspectiveFovRH(1.6f, 1.f, 0.05f, 100.f);
    uint32_t backCells = 0u;   // settled cells on the wall x = -2 (behind a fixed camera)
    double backSum = 0.0;
    bool foundAnchor = false;
    const auto readCells = [&](double& mean, double& minE, double& maxE, uint32_t& cells, uint32_t& counter2)
    {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = kCapacity * 16u;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Buffer> stagingA, stagingB, stagingKeys, stagingCounters;
        device->CreateBuffer(&desc, nullptr, &stagingA);
        device->CreateBuffer(&desc, nullptr, &stagingB);
        desc.ByteWidth = kCapacity * 4u;
        device->CreateBuffer(&desc, nullptr, &stagingKeys);
        desc.ByteWidth = sc::SurfaceCacheGrid::kCounterWords * 4u;
        device->CreateBuffer(&desc, nullptr, &stagingCounters);
        command->CopyResource(stagingA.Get(), grid[1].Get());
        command->CopyResource(stagingB.Get(), grid[2].Get());
        command->CopyResource(stagingKeys.Get(), grid[0].Get());
        command->CopyResource(stagingCounters.Get(), grid[6].Get());
        D3D11_MAPPED_SUBRESOURCE ma{}, mb{}, mk{}, mc{};
        command->Map(stagingA.Get(), 0u, D3D11_MAP_READ, 0u, &ma);
        command->Map(stagingB.Get(), 0u, D3D11_MAP_READ, 0u, &mb);
        const uint32_t* cb = static_cast<const uint32_t*>(mb.pData);
        backCells = 0u;
        backSum = 0.0;
        foundAnchor = false;
        command->Map(stagingKeys.Get(), 0u, D3D11_MAP_READ, 0u, &mk);
        command->Map(stagingCounters.Get(), 0u, D3D11_MAP_READ, 0u, &mc);
        const uint32_t* a = static_cast<const uint32_t*>(ma.pData);
        const uint32_t* k = static_cast<const uint32_t*>(mk.pData);
        const auto* counters = static_cast<const uint32_t*>(mc.pData);
        counter2 = counters[2];
        // Count only cell rays, including the quarter-rate offscreen cells.
        const uint32_t cellBudget = rayBudget - std::min(8192u, rayBudget / 8u);
        const uint32_t pending = counters[13];
        CHECK(ctx, pending <= counters[0]);
        const uint32_t requested = (counters[0] - pending) * c.maxRaysPerCell +
                                   pending * std::max(1u, c.maxRaysPerCell / 4u);
        CHECK_EQ(ctx, counters[3], std::min(cellBudget, requested));
        double sum = 0.0;
        cells = 0u;
        minE = 1e30;
        maxE = 0.0;
        for (uint32_t i = 0u; i < kCapacity; ++i)
        {
            if (k[i] == 0u || a[i * 4u + 3u] < std::min(32u, maxSamples))
                continue;
            float px = 0.f;
            std::memcpy(&px, &cb[i * 4u], sizeof(px));
            if (checkAnchor && std::abs(px + 2.f) < 1e-4f)
            {
                // Independent intersection of the first 32 frames of ScLookAround
                // with x = -2: ray 14629 in frame 29 is closest to the centre
                // of the back-wall patch with y and z in [0, 0.5).
                float yz[2];
                std::memcpy(yz, &cb[i * 4u + 1u], sizeof(yz));
                if (std::abs(yz[0] - 0.27346925f) < 1e-4f && std::abs(yz[1] - 0.25126271f) < 1e-4f)
                    foundAnchor = true;
            }
            for (uint32_t ch = 0u; ch < 3u; ++ch)
            {
                float e = 0.f;
                std::memcpy(&e, &a[i * 4u + ch], sizeof(e));
                sum += e;
                minE = std::min(minE, static_cast<double>(e));
                maxE = std::max(maxE, static_cast<double>(e));
                if (px < -1.9f)
                    backSum += e / 3.0;
            }
            if (px < -1.9f)
                ++backCells;
            ++cells;
        }
        command->Unmap(stagingA.Get(), 0u);
        command->Unmap(stagingB.Get(), 0u);
        command->Unmap(stagingKeys.Get(), 0u);
        command->Unmap(stagingCounters.Get(), 0u);
        if (checkAnchor)
            CHECK(ctx, foundAnchor);
        mean = cells > 0u ? sum / (3.0 * cells) : 0.0;
    };

    // Outside: on the +x axis, looking back at the box (its face x = 2).
    const Vec3 cameraPosition = outside ? Vec3{ 6.f, 0.2f, -0.15f } : Vec3{ 0.1f, 0.2f, -0.15f };
    constexpr uint32_t kFrames = 480u;
    double meanBefore = 0.0, minBefore = 0.0, maxBefore = 0.0;
    uint32_t cellsBefore = 0u, fullBefore = 0u;
    for (uint32_t frame = 1u; frame <= kFrames; ++frame)
    {
        const Vec3 dir = outside ? directions[1] : fixedCamera ? directions[0] : directions[frame % 6u];
        const Vec3 up = std::fabs(dir.y) > 0.5f ? Vec3{ 0.f, 0.f, 1.f } : Vec3{ 0.f, 1.f, 0.f };
        const Mat4 view = Mat4::LookAtRH(cameraPosition, cameraPosition + dir, up);
        const Mat4 viewProj = proj * view;
        FrameConstants fc{};
        std::memcpy(fc.viewMatrix, view.Data(), sizeof(fc.viewMatrix));
        std::memcpy(fc.projMatrix, proj.Data(), sizeof(fc.projMatrix));
        std::memcpy(fc.viewProjMatrix, viewProj.Data(), sizeof(fc.viewProjMatrix));
        std::memcpy(fc.invViewProjMatrix, viewProj.Inverse().Data(), sizeof(fc.invViewProjMatrix));
        fc.cameraPosition[0] = cameraPosition.x;
        fc.cameraPosition[1] = cameraPosition.y;
        fc.cameraPosition[2] = cameraPosition.z;
        fc.cameraPosition[3] = 1.f;
        fc.nearPlane = 0.05f;
        fc.farPlane = 100.f;
        fc.ambientColor[0] = fc.ambientColor[1] = fc.ambientColor[2] = ambient;
        fc.ambientColor[3] = 1.f;
        command->UpdateSubresource(perFrame.Get(), 0u, nullptr, &fc, 0u, 0u);
        c.frame = frame;
        command->UpdateSubresource(params.Get(), 0u, nullptr, &c, 0u, 0u);

        command->CSSetShader(kernels[kBegin].Get(), nullptr, 0u);
        command->Dispatch(1u, 1u, 1u);
        command->CSSetShader(kernels[kRegister].Get(), nullptr, 0u);
        command->Dispatch((kSize / 4u + 7u) / 8u, (kSize / 4u + 7u) / 8u, 1u);
        command->CSSetShader(kernels[kPending].Get(), nullptr, 0u);
        command->Dispatch(kCapacity / 64u, 1u, 1u);
        command->CSSetShader(kernels[kTrace].Get(), nullptr, 0u);
        command->Dispatch((c.rayBudget + 63u) / 64u, 1u, 1u);
        command->CSSetShader(kernels[kResolve].Get(), nullptr, 0u);
        command->Dispatch(kCapacity / 64u, 1u, 1u);
        command->CSSetShader(kernels[kAge].Get(), nullptr, 0u);
        command->Dispatch(kCapacity / 64u, 1u, 1u);
        if (frame == kFrames - 60u)
            readCells(meanBefore, minBefore, maxBefore, cellsBefore, fullBefore);
    }
    double mean = 0.0, minE = 0.0, maxE = 0.0;
    uint32_t cells = 0u, full = 0u;
    readCells(mean, minE, maxE, cells, full);
    // L = e / (1 - a) with a = 0.5: E = pi * L = 2 pi e. Outside the convex
    // box every ray leaves the scene: E = pi * ambient.
    const double expected = outside ? 3.14159265358979 * ambient : 2.0 * 3.14159265358979 * emission;
    std::fprintf(stdout, "  # test_gi.cpp: WARP furnace (%s): %u cells, mean E %.4f (expected %.4f), min %.4f, max %.4f; "
                         "60 frames earlier %u cells, mean %.4f\n",
                 label, cells, mean, expected, minE, maxE, cellsBefore, meanBefore);
    const double backMean = backCells > 0u ? backSum / backCells : 0.0;
    if (fixedCamera)
    {
        std::fprintf(stdout, "  # test_gi.cpp: WARP furnace (%s): wall behind the camera: %u settled cells, mean E %.4f\n",
                     label, backCells, backMean);
        CHECK(ctx, backCells > 40u);
    }
    CHECK(ctx, cells > (outside ? 40u : 100u));
    if (expected > 0.0)
    {
        if (fixedCamera)
            CHECK(ctx, std::fabs(backMean - expected) < 0.05 * expected);
        CHECK(ctx, std::fabs(mean - expected) < 0.03 * expected);
        CHECK(ctx, minE > 0.9 * expected);
        CHECK(ctx, maxE < 1.1 * expected);
        CHECK(ctx, std::fabs(mean - meanBefore) < 0.01 * expected);   // settled, not drifting
    }
    else
    {
        // Dark room: the start values (the far field) must have died out and
        // nothing from outside may keep a cell lit (far field here: 0.2 pi = 0.63).
        CHECK(ctx, maxE < 1e-3);
        CHECK(ctx, mean < 1e-4);
        if (fixedCamera)
            CHECK(ctx, backMean < 1e-4);
    }
    CHECK_EQ(ctx, full, 0u);

    if (checkAnchor)
    {
        // Two occupied slots with no pending work. Relighting must reach the
        // dormant near slot, leave the distant one alone and preserve geometry.
        const auto upload = [&](int index, const void* data, uint32_t bytes)
        {
            D3D11_BOX box{ 0, 0, 0, bytes, 1, 1 };
            command->UpdateSubresource(grid[index].Get(), 0u, &box, data, 0u, 0u);
        };
        const uint32_t keys[] = { 42u, 43u };
        const uint32_t sampleCells[] = { 0u, 0u, 0u, 512u, 0u, 0u, 0u, 512u };
        const float anchors[] = { 0, 0, 0, 0, 100, 0, 0, 0 };
        constexpr uint32_t words = sc::SurfaceCacheGrid::kAccumWords;
        uint32_t accum[2 * words]{};
        accum[11] = 77u;
        accum[12] = accum[words + 12] = 0x81000000u;
        upload(0, keys, sizeof(keys));
        upload(1, sampleCells, sizeof(sampleCells));
        upload(2, anchors, sizeof(anchors));
        upload(4, accum, sizeof(accum));
        const UINT zero[4]{};
        command->ClearUnorderedAccessViewUint(gridViews[6].Get(), zero);
        c.capacityMask = 1u;
        c.materialIndex = sc::CacheLightChange::Unlit;
        c.albedoFactor[0] = c.albedoFactor[1] = c.albedoFactor[2] = 0.f;
        c.albedoFactor[3] = 2.f;
        c.rayLength = 10.f;
        command->UpdateSubresource(params.Get(), 0u, nullptr, &c, 0u, 0u);
        command->CSSetShader(kernels[kRelight].Get(), nullptr, 0u);
        command->Dispatch(1u, 1u, 1u);
        const auto read = [&](int index, uint32_t* values, uint32_t bytes)
        {
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = bytes;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Buffer> buffer;
            if (FAILED(device->CreateBuffer(&desc, nullptr, &buffer)))
                return false;
            D3D11_BOX box{ 0, 0, 0, bytes, 1, 1 };
            command->CopySubresourceRegion(buffer.Get(), 0u, 0u, 0u, 0u, grid[index].Get(), 0u, &box);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(command->Map(buffer.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)))
                return false;
            std::memcpy(values, mapped.pData, bytes);
            command->Unmap(buffer.Get(), 0u);
            return true;
        };
        uint32_t result[8]{};
        CHECK(ctx, read(1, result, sizeof(result)));
        CHECK(ctx, read(4, accum, sizeof(accum)));
        CHECK_EQ(ctx, result[3], 0u);
        CHECK_EQ(ctx, result[7], 512u);
        CHECK_EQ(ctx, accum[11], 77u);
        CHECK_EQ(ctx, accum[12], 1u << 27u);
        CHECK_EQ(ctx, accum[words + 12], 0x81000000u);
    }
#else
    (void)ctx;
    (void)rayBudget;
    (void)maxSamples;
    (void)label;
    (void)fixedCamera;
    (void)emission;
    (void)ambient;
    (void)rayLength;
    (void)outside;
    std::fprintf(stdout, "  # test_gi.cpp: no DX11 backend, WARP furnace skipped\n");
#endif
}

void TestSurfaceCacheFurnaceOnWarp(test::TestContext& ctx)
{
    RunSurfaceCacheFurnace(ctx, 16384u, 128u, "16 rays per cell");
}

void TestSurfaceCacheFurnaceSmallBudgetOnWarp(test::TestContext& ctx)
{
    RunSurfaceCacheFurnace(ctx, 256u, 8u, "256 rays for all cells");
}

void TestSurfaceCacheFurnaceFixedCameraOnWarp(test::TestContext& ctx)
{
    RunSurfaceCacheFurnace(ctx, 16384u, 128u, "fixed camera", true);
}

void TestSurfaceCacheDarkRoomOnWarp(test::TestContext& ctx)
{
    RunSurfaceCacheFurnace(ctx, 16384u, 128u, "dark closed room, bright sky outside", true, 0.f, 0.2f);
}

// The room is larger than the ray length (rays of 3 m in a 4 m box: about half
// of them end in the air). A ray that ends has not left the room.
void TestSurfaceCacheDarkRoomShortRaysOnWarp(test::TestContext& ctx)
{
    RunSurfaceCacheFurnace(ctx, 16384u, 128u, "dark closed room, rays shorter than the room", false, 0.f, 0.2f, 3.f);
}

// The other side of the same rule: a ray that ends with nothing ahead still
// takes the sky (the outer faces of the box, 3 m rays, far field 0.2 pi).
void TestSurfaceCacheOpenSkyShortRaysOnWarp(test::TestContext& ctx)
{
    RunSurfaceCacheFurnace(ctx, 16384u, 128u, "box from outside, short rays", false, 0.f, 0.2f, 3.f, true);
}

// =============================================================================
// Package 4: resolve for shading and upsampling in the PBR shaders
// =============================================================================

// CPU copy of the cache key (ScPcg, ScMakeKeyAt in surface_cache_common.hlsl).
uint32_t ScPcgCpu(uint32_t v)
{
    const uint32_t state = v * 747796405u + 2891336453u;
    const uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

struct ScKeyCpu { uint32_t start; uint32_t key; };

ScKeyCpu ScMakeKeyAtCpu(int32_t qx, int32_t qy, int32_t qz, uint32_t level, uint32_t bucket)
{
    const uint32_t tag = level * 8u + bucket;
    const uint32_t ux = static_cast<uint32_t>(qx), uy = static_cast<uint32_t>(qy), uz = static_cast<uint32_t>(qz);
    ScKeyCpu k{};
    k.start = ScPcgCpu(ux + ScPcgCpu(uy + ScPcgCpu(uz + ScPcgCpu(tag))));
    uint32_t h = ScPcgCpu(tag ^ 0x68E31DA4u);
    h = ScPcgCpu(h ^ uz * 0x1B873593u);
    h = ScPcgCpu(h ^ uy * 0xCC9E2D51u);
    h = ScPcgCpu(h ^ ux * 0x85EBCA6Bu);
    k.key = std::clamp(h, 1u, 0xFFFFFFFEu);   // never 0 (empty) or SC_TOMBSTONE
    return k;
}

uint32_t ScLevelCpu(const Vec3& p, const Vec3& camera, float levelDistance)
{
    const float d = (p - camera).Length() / levelDistance;
    return d <= 1.f ? 0u : std::min(static_cast<uint32_t>(std::floor(std::log2(d))) + 1u, 15u);
}

// The resolve (shaders/surface_cache_apply.hlsl) and the upsampling of
// shaders/pbr_gi.hlsl on WARP. A floor y = 0 seen at an angle (sky at the top),
// a cache filled on the CPU with E linear in x and z at every cell centre:
// trilinear interpolation must reproduce the linear function exactly, a hole
// without cells must give the far field (ambient * pi, flagged by a negative
// depth), the sky must stay 0. The upsampling must follow the same function at
// full resolution, and not apply with the white fallback texture bound
// (transparent pass) or with the flag off.
void TestSurfaceCacheApplyOnWarp(test::TestContext& ctx)
{
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    namespace sc = engine::renderer::addons::surface_cache;
    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> command;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                   D3D11_SDK_VERSION, &device, nullptr, &command);
    CHECK(ctx, SUCCEEDED(hr));
    if (FAILED(hr))
        return;

    static const char* const kUpsamplePs = R"(#include "surface_cache_common.hlsl"
#include "pbr_gi.hlsl"
Texture2D<float> tDepth : register(t8);
float4 main(float4 pos : SV_POSITION) : SV_Target
{
    uint w, h;
    tDepth.GetDimensions(w, h);
    const int2 p = int2(pos.xy);
    const float d = tDepth.Load(int3(p, 0));
    if (d <= 0.0f)   // sky (reversed depth: far = 0)
        return float4(0.0f, 0.0f, 0.0f, -1.0f);
    const float2 uv = (float2(p) + 0.5f) / float2(w, h);
    const float4 hp = mul(invViewProjMatrix, float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, d, 1.0f));
    float3 e;
    float coverage;
    const bool applied = KromSampleGI(pos.xy, hp.xyz / hp.w, float3(0.0f, 1.0f, 0.0f), e, coverage);
    return float4(e, applied ? coverage : -0.5f);
}
)";
    const auto compile = [&](const char* source, assets::ShaderStage stage, const char* name, std::vector<uint8_t>& out)
    {
        assets::ShaderAsset shader{};
        shader.debugName = name;
        shader.stage = stage;
        shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        shader.entryPoint = "main";
        shader.sourceCode = source;
        assets::CompiledShaderArtifact compiled{};
        std::string error;
        const bool ok = ShaderCompiler::CompileForTarget(shader, assets::ShaderTargetProfile::DirectX11_SM5, compiled, &error);
        if (!ok)
            std::fprintf(stderr, "test_gi.cpp: %s: %s\n", name, error.c_str());
        out = compiled.bytecode;
        return ok && !out.empty();
    };
    std::vector<uint8_t> vsCode, applyCode, upsampleCode;
    bool ok = compile(sc::kFullscreenVsHlsl, assets::ShaderStage::Vertex, "gi_fullscreen.vs", vsCode) &&
              compile(sc::kApplyPsHlsl[0], assets::ShaderStage::Fragment, "surface_cache_apply.ps", applyCode) &&
              compile(kUpsamplePs, assets::ShaderStage::Fragment, "gi_upsample_test.ps", upsampleCode);
    CHECK(ctx, ok);
    if (!ok)
        return;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> applyPs, upsamplePs;
    ok = SUCCEEDED(device->CreateVertexShader(vsCode.data(), vsCode.size(), nullptr, &vs)) &&
         SUCCEEDED(device->CreatePixelShader(applyCode.data(), applyCode.size(), nullptr, &applyPs)) &&
         SUCCEEDED(device->CreatePixelShader(upsampleCode.data(), upsampleCode.size(), nullptr, &upsamplePs));
    CHECK(ctx, ok);
    if (!ok)
        return;

    // Camera 2 m above the floor, looking down at 25 degrees: the floor reaches
    // beyond 32 m (cell levels 0 to 3), the top rows show the sky.
    constexpr uint32_t kW = 160u, kH = 96u;
    constexpr uint32_t kHalfW = (kW + 1u) / 2u, kHalfH = (kH + 1u) / 2u;
    const Vec3 camera{ 0.3f, 2.f, 0.2f };
    const Vec3 forward = Vec3{ 0.f, -0.42f, -0.9f }.Normalized();
    const Mat4 view = Mat4::LookAtRH(camera, camera + forward, Vec3{ 0.f, 1.f, 0.f });
    // Reversed depth like the engine's scene depth (IDevice::GetClipSpaceAdjustment).
    Mat4 reverseZ = Mat4::Identity();
    reverseZ.m[2][2] = -1.f;
    reverseZ.m[3][2] = 1.f;
    const Mat4 proj = reverseZ * Mat4::PerspectiveFovRH(1.2f, static_cast<float>(kW) / kH, 0.1f, 200.f);
    const Mat4 viewProj = proj * view;
    const Mat4 invViewProj = viewProj.Inverse();
    const auto pixelRay = [&](float px, float py)
    {
        const float ndcX = (px + 0.5f) / kW * 2.f - 1.f;
        const float ndcY = 1.f - (py + 0.5f) / kH * 2.f;
        const math::Vec4 a = invViewProj * math::Vec4{ ndcX, ndcY, 0.2f, 1.f };
        const Vec3 p{ a.x / a.w, a.y / a.w, a.z / a.w };
        return (p - camera).Normalized();
    };
    // Floor hit and clip depth per pixel (reversed: 0 = sky).
    std::vector<float> depth(kW * kH, 0.f);
    std::vector<Vec3> hitPos(kW * kH, Vec3{ 0.f, 0.f, 0.f });
    for (uint32_t y = 0u; y < kH; ++y)
        for (uint32_t x = 0u; x < kW; ++x)
        {
            const Vec3 d = pixelRay(static_cast<float>(x), static_cast<float>(y));
            if (d.y >= -1e-3f)
                continue;
            const float t = -camera.y / d.y;
            const Vec3 p = camera + d * t;
            if (t > 150.f)
                continue;
            const math::Vec4 clip = viewProj * math::Vec4{ p, 1.f };
            depth[y * kW + x] = clip.z / clip.w;
            hitPos[y * kW + x] = p;
        }

    // E at a point: linear in x and z (W/m^2).
    const auto linearE = [](const Vec3& p) { return Vec3{ 3.f + 0.05f * p.x, 2.f + 0.04f * p.z, 1.f + 0.02f * p.x - 0.01f * p.z }; };
    const float ambient = 0.2f;
    const float farField = ambient * 3.14159265f;
    const float cellSize = 0.5f, levelDistance = 8.f;
    constexpr uint32_t kCapacity = sc::SurfaceCacheGrid::kCapacity;

    // Cells of the floor (+Y bucket, q.y = 0) on four levels; hole: no cells with
    // a centre |x| < 1.5 (second run).
    // accum: SC_ACCUM_WORDS words per slot, the display value the resolve reads in words 8 to 10.
    const auto fillGrid = [&](bool hole, std::vector<uint32_t>& keys, std::vector<uint32_t>& cellA, std::vector<uint32_t>& cellB,
                              std::vector<uint32_t>& accum)
    {
        keys.assign(kCapacity, 0u);
        cellA.assign(kCapacity * 4u, 0u);
        cellB.assign(kCapacity * 4u, 0u);
        accum.assign(kCapacity * sc::SurfaceCacheGrid::kAccumWords, 0u);
        uint32_t full = 0u;
        for (uint32_t level = 0u; level < 4u; ++level)
        {
            const float size = cellSize * std::exp2(static_cast<float>(level));
            const int32_t range = static_cast<int32_t>(std::ceil(80.f / size));
            for (int32_t qz = -range; qz <= range / 4; ++qz)
                for (int32_t qx = -range; qx <= range; ++qx)
                {
                    const Vec3 centre{ (static_cast<float>(qx) + 0.5f) * size, 0.f, (static_cast<float>(qz) + 0.5f) * size };
                    if (hole && std::fabs(centre.x) < 1.5f)
                        continue;
                    const ScKeyCpu k = ScMakeKeyAtCpu(qx, 0, qz, level, 2u);
                    uint32_t slot = UINT32_MAX;
                    for (uint32_t i = 0u; i < 16u; ++i)
                    {
                        const uint32_t s = (k.start + i * (i + 1u) / 2u) & (kCapacity - 1u);
                        if (keys[s] == 0u) { slot = s; break; }
                    }
                    if (slot == UINT32_MAX) { ++full; continue; }
                    keys[slot] = k.key;
                    const Vec3 e = linearE(centre);
                    std::memcpy(&cellA[slot * 4u + 0u], &e.x, 4u);
                    std::memcpy(&cellA[slot * 4u + 1u], &e.y, 4u);
                    std::memcpy(&cellA[slot * 4u + 2u], &e.z, 4u);
                    cellA[slot * 4u + 3u] = 64u;
                    std::memcpy(&accum[slot * sc::SurfaceCacheGrid::kAccumWords + 8u], &e.x, 4u);
                    std::memcpy(&accum[slot * sc::SurfaceCacheGrid::kAccumWords + 9u], &e.y, 4u);
                    std::memcpy(&accum[slot * sc::SurfaceCacheGrid::kAccumWords + 10u], &e.z, 4u);
                    // Registered surface point: on the floor somewhere in the cell.
                    const Vec3 surface{ centre.x + 0.2f * size, 0.f, centre.z - 0.1f * size };
                    std::memcpy(&cellB[slot * 4u + 0u], &surface.x, 4u);
                    std::memcpy(&cellB[slot * 4u + 1u], &surface.y, 4u);
                    std::memcpy(&cellB[slot * 4u + 2u], &surface.z, 4u);
                }
        }
        return full;
    };

    const auto makeSrvBuffer = [&](const std::vector<uint32_t>& data, uint32_t stride, ComPtr<ID3D11Buffer>& buffer,
                                   ComPtr<ID3D11ShaderResourceView>& srv)
    {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(data.size() * 4u);
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = stride;
        D3D11_SUBRESOURCE_DATA init{ data.data(), 0u, 0u };
        bool r = SUCCEEDED(device->CreateBuffer(&desc, &init, &buffer));
        D3D11_SHADER_RESOURCE_VIEW_DESC d{};
        d.Format = DXGI_FORMAT_UNKNOWN;
        d.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        d.Buffer.NumElements = desc.ByteWidth / stride;
        return r && SUCCEEDED(device->CreateShaderResourceView(buffer.Get(), &d, &srv));
    };
    const auto makeTexture = [&](uint32_t w, uint32_t h, DXGI_FORMAT format, const void* data, uint32_t pitch, bool rt,
                                 ComPtr<ID3D11Texture2D>& tex, ComPtr<ID3D11ShaderResourceView>* srv,
                                 ComPtr<ID3D11RenderTargetView>* rtv)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = 1u;
        desc.ArraySize = 1u;
        desc.Format = format;
        desc.SampleDesc.Count = 1u;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (rt ? D3D11_BIND_RENDER_TARGET : 0u);
        D3D11_SUBRESOURCE_DATA init{ data, pitch, 0u };
        bool r = SUCCEEDED(device->CreateTexture2D(&desc, data ? &init : nullptr, &tex));
        if (r && srv)
            r = SUCCEEDED(device->CreateShaderResourceView(tex.Get(), nullptr, srv->GetAddressOf()));
        if (r && rtv)
            r = SUCCEEDED(device->CreateRenderTargetView(tex.Get(), nullptr, rtv->GetAddressOf()));
        return r;
    };
    const auto readTexture = [&](ID3D11Texture2D* tex, uint32_t w, uint32_t h, DXGI_FORMAT format, uint32_t texelBytes,
                                 std::vector<uint8_t>& out)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = 1u;
        desc.ArraySize = 1u;
        desc.Format = format;
        desc.SampleDesc.Count = 1u;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging)))
            return false;
        command->CopyResource(staging.Get(), tex);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(command->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &m)))
            return false;
        out.resize(static_cast<size_t>(w) * h * texelBytes);
        for (uint32_t y = 0u; y < h; ++y)
            std::memcpy(out.data() + static_cast<size_t>(y) * w * texelBytes,
                        static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch, w * texelBytes);
        command->Unmap(staging.Get(), 0u);
        return true;
    };
    ComPtr<ID3D11Texture2D> depthTex, giTex, outTex, whiteTex;
    ComPtr<ID3D11ShaderResourceView> depthSrv, giSrv, whiteSrv;
    ComPtr<ID3D11RenderTargetView> giRtv, outRtv;
    const uint32_t white = 0xFFFFFFFFu;
    ok = makeTexture(kW, kH, DXGI_FORMAT_R32_FLOAT, depth.data(), kW * 4u, false, depthTex, &depthSrv, nullptr) &&
         makeTexture(kHalfW, kHalfH, DXGI_FORMAT_R32G32B32A32_FLOAT, nullptr, 0u, true, giTex, &giSrv, &giRtv) &&
         makeTexture(kW, kH, DXGI_FORMAT_R32G32B32A32_FLOAT, nullptr, 0u, true, outTex, nullptr, &outRtv) &&
         makeTexture(1u, 1u, DXGI_FORMAT_R8G8B8A8_UNORM, &white, 4u, false, whiteTex, &whiteSrv, nullptr);
    CHECK(ctx, ok);
    if (!ok)
        return;

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.Usage = D3D11_USAGE_DEFAULT;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.ByteWidth = sizeof(FrameConstants);
    ComPtr<ID3D11Buffer> perFrame, params;
    ok = SUCCEEDED(device->CreateBuffer(&cbDesc, nullptr, &perFrame));
    cbDesc.ByteWidth = sizeof(sc::SurfaceCacheConstants);
    ok = ok && SUCCEEDED(device->CreateBuffer(&cbDesc, nullptr, &params));
    CHECK(ctx, ok);
    if (!ok)
        return;
    const auto setFrame = [&](uint32_t giFlags)
    {
        FrameConstants fc{};
        std::memcpy(fc.viewMatrix, view.Data(), sizeof(fc.viewMatrix));
        std::memcpy(fc.projMatrix, proj.Data(), sizeof(fc.projMatrix));
        std::memcpy(fc.viewProjMatrix, viewProj.Data(), sizeof(fc.viewProjMatrix));
        std::memcpy(fc.invViewProjMatrix, invViewProj.Data(), sizeof(fc.invViewProjMatrix));
        fc.cameraPosition[0] = camera.x; fc.cameraPosition[1] = camera.y; fc.cameraPosition[2] = camera.z; fc.cameraPosition[3] = 1.f;
        fc.cameraForward[0] = forward.x; fc.cameraForward[1] = forward.y; fc.cameraForward[2] = forward.z;
        fc.screenSize[0] = static_cast<float>(kW);
        fc.screenSize[1] = static_cast<float>(kH);
        fc.screenSize[2] = 1.f / kW;
        fc.screenSize[3] = 1.f / kH;
        fc.ambientColor[0] = fc.ambientColor[1] = fc.ambientColor[2] = ambient;
        fc.ambientColor[3] = 1.f;
        fc.nearPlane = 0.1f;
        fc.farPlane = 200.f;
        sc::SurfaceCacheFrameParams gp{};
        gp.flags = giFlags;
        gp.strength = 1.f;
        gp.depthTolerance = 0.1f;
        WriteFrameParameterBlock(fc, sc::kSurfaceCacheFrameParameterBlock, gp);
        command->UpdateSubresource(perFrame.Get(), 0u, nullptr, &fc, 0u, 0u);
        sc::SurfaceCacheConstants c{};
        c.capacityMask = kCapacity - 1u;
        c.frame = 1u;
        c.cellSize = cellSize;
        c.levelDistance = levelDistance;
        c.viewportWidth = kW;
        c.viewportHeight = kH;
        c.flags = sc::kSurfaceCacheFlagApplyHalf;   // half resolution; no IBL, no probes: the far field is ambient * pi
        command->UpdateSubresource(params.Get(), 0u, nullptr, &c, 0u, 0u);
    };
    D3D11_RASTERIZER_DESC rasterDesc{};
    rasterDesc.FillMode = D3D11_FILL_SOLID;
    rasterDesc.CullMode = D3D11_CULL_NONE;   // as the add-on's pipelines (CullMode::None)
    rasterDesc.DepthClipEnable = TRUE;
    ComPtr<ID3D11RasterizerState> raster;
    CHECK(ctx, SUCCEEDED(device->CreateRasterizerState(&rasterDesc, &raster)));
    const auto draw = [&](ID3D11PixelShader* ps, ID3D11RenderTargetView* rtv, uint32_t w, uint32_t h)
    {
        command->RSSetState(raster.Get());
        D3D11_VIEWPORT vp{ 0.f, 0.f, static_cast<float>(w), static_cast<float>(h), 0.f, 1.f };
        command->RSSetViewports(1u, &vp);
        command->OMSetRenderTargets(1u, &rtv, nullptr);
        command->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        command->IASetInputLayout(nullptr);
        command->VSSetShader(vs.Get(), nullptr, 0u);
        command->PSSetShader(ps, nullptr, 0u);
        ID3D11Buffer* cbs[4] = { perFrame.Get(), nullptr, nullptr, params.Get() };
        command->VSSetConstantBuffers(0u, 4u, cbs);
        command->PSSetConstantBuffers(0u, 4u, cbs);
        command->Draw(3u, 0u);
        ID3D11RenderTargetView* none = nullptr;
        command->OMSetRenderTargets(1u, &none, nullptr);
    };

    // View depth the resolve stores per half-resolution texel (nearest of 2 x 2,
    // 0 = sky): pixels with no tap within the depth tolerance (the floor far
    // away at a grazing angle) take the closest tap by design and are only counted.
    std::vector<float> texelDepth(kHalfW * kHalfH, 0.f);
    for (uint32_t y = 0u; y < kHalfH; ++y)
        for (uint32_t x = 0u; x < kHalfW; ++x)
        {
            float best = 0.f;
            for (uint32_t i = 0u; i < 4u; ++i)
            {
                const uint32_t px = x * 2u + (i & 1u), py = y * 2u + (i >> 1u);
                if (px < kW && py < kH && depth[py * kW + px] > best)
                {
                    best = depth[py * kW + px];
                    texelDepth[y * kHalfW + x] = Vec3::Dot(hitPos[py * kW + px] - camera, forward);
                }
            }
        }
    const auto hasMatchingTap = [&](uint32_t x, uint32_t y)
    {
        const float d = Vec3::Dot(hitPos[y * kW + x] - camera, forward);
        const int32_t bx = static_cast<int32_t>(std::floor((static_cast<float>(x) + 0.5f) * 0.5f - 0.5f));
        const int32_t by = static_cast<int32_t>(std::floor((static_cast<float>(y) + 0.5f) * 0.5f - 0.5f));
        for (int32_t i = 0; i < 4; ++i)
        {
            const int32_t qx = std::clamp(bx + (i & 1), 0, static_cast<int32_t>(kHalfW) - 1);
            const int32_t qy = std::clamp(by + (i >> 1), 0, static_cast<int32_t>(kHalfH) - 1);
            const float t = texelDepth[static_cast<uint32_t>(qy) * kHalfW + static_cast<uint32_t>(qx)];
            if (t > 0.f && std::fabs(t - d) < 0.1f * d)
                return true;
        }
        return false;
    };

    for (int run = 0; run < 2; ++run)
    {
        const bool hole = run == 1;
        std::vector<uint32_t> keys, cellA, cellB, accum;
        CHECK_EQ(ctx, fillGrid(hole, keys, cellA, cellB, accum), 0u);
        ComPtr<ID3D11Buffer> bk, ba, bb, bc;
        ComPtr<ID3D11ShaderResourceView> sk, sa, sb, sacc;
        ok = makeSrvBuffer(keys, 4u, bk, sk) && makeSrvBuffer(cellA, 16u, ba, sa) && makeSrvBuffer(cellB, 16u, bb, sb) &&
             makeSrvBuffer(accum, 4u, bc, sacc);
        CHECK(ctx, ok);
        if (!ok)
            return;

        // Resolve in half resolution.
        setFrame(sc::kSurfaceCacheShadeFlagEnabled);
        ID3D11ShaderResourceView* applySrvs[16] = {};
        applySrvs[8] = depthSrv.Get();
        applySrvs[12] = sk.Get();
        applySrvs[13] = sa.Get();
        applySrvs[14] = sb.Get();
        applySrvs[15] = sacc.Get();
        command->PSSetShaderResources(0u, 16u, applySrvs);
        draw(applyPs.Get(), giRtv.Get(), kHalfW, kHalfH);
        ID3D11ShaderResourceView* noSrvs[22] = {};
        command->PSSetShaderResources(0u, 22u, noSrvs);
        std::vector<uint8_t> giBytes;
        CHECK(ctx, readTexture(giTex.Get(), kHalfW, kHalfH, DXGI_FORMAT_R32G32B32A32_FLOAT, 16u, giBytes));
        if (giBytes.empty())
            return;

        uint32_t sky = 0u, skyWrong = 0u, interpolated = 0u, farFieldTexels = 0u, wrong = 0u, holeChecked = 0u, holeWrong = 0u;
        double maxRel = 0.0;
        for (uint32_t y = 0u; y < kHalfH; ++y)
            for (uint32_t x = 0u; x < kHalfW; ++x)
            {
                const float* t = reinterpret_cast<const float*>(giBytes.data()) + (y * kHalfW + x) * 4u;
                const float r = t[0], g = t[1], b = t[2], a = t[3];
                // Nearest of the 2 x 2 pixels, as the shader picks it.
                float best = 0.f;
                Vec3 p{ 0.f, 0.f, 0.f };
                for (uint32_t i = 0u; i < 4u; ++i)
                {
                    const uint32_t px = x * 2u + (i & 1u), py = y * 2u + (i >> 1u);
                    if (px >= kW || py >= kH)
                        continue;
                    if (depth[py * kW + px] > best)
                    {
                        best = depth[py * kW + px];
                        p = hitPos[py * kW + px];
                    }
                }
                if (best <= 0.f)
                {
                    ++sky;
                    if (a != 0.f || r != 0.f)
                        ++skyWrong;
                    continue;
                }
                // Far-away texels: the reconstructed normal gets noisy in 16-bit depth steps; skip.
                if ((p - camera).Length() > 60.f)
                    continue;
                const Vec3 e = linearE(p);
                const uint32_t level = ScLevelCpu(p, camera, levelDistance);
                // The hole has no cells on levels 0 to 2. In the band before level 3
                // (SC_LEVEL_BLEND, the outer quarter of level 2) the resolve fades to
                // level 3, whose 4 m cells reach across the hole: no far field there.
                const bool fadesToLevel3 = level == 2u && (p - camera).Length() > 0.75f * 4.f * levelDistance;
                const bool inHole = hole && std::fabs(p.x) < 0.4f && level <= 2u && !fadesToLevel3;
                if (a < 0.f)
                    ++farFieldTexels;
                else
                    ++interpolated;
                if (inHole)
                {
                    ++holeChecked;
                    if (a >= 0.f || std::fabs(r - farField) > 0.01f || std::fabs(g - farField) > 0.01f)
                        ++holeWrong;
                    continue;
                }
                if (hole && std::fabs(p.x) < 3.5f)
                    continue;   // edge of the hole: partly far field
                const double rel = std::max({ std::fabs(r - e.x) / e.x, std::fabs(g - e.y) / e.y, std::fabs(b - e.z) / e.z });
                maxRel = std::max(maxRel, rel);
                if (a <= 0.f || rel > 0.01)
                {
                    if (++wrong <= 3u)
                        std::fprintf(stdout, "  # test_gi.cpp: apply texel %u,%u at (%.2f, %.2f, %.2f): %.4f %.4f %.4f a=%.3f, expected %.4f %.4f %.4f\n",
                                     x, y, p.x, p.y, p.z, r, g, b, a, e.x, e.y, e.z);
                }
            }
        std::fprintf(stdout, "  # test_gi.cpp: WARP apply (%s): %u interpolated, %u far field, %u sky, max rel. error %.5f, "
                             "%u wrong, %u hole texels checked (%u wrong), %u sky wrong\n",
                     hole ? "with hole" : "full cache", interpolated, farFieldTexels, sky, maxRel, wrong, holeChecked, holeWrong, skyWrong);
        CHECK(ctx, sky > 0u && interpolated > 500u);
        CHECK_EQ(ctx, skyWrong, 0u);
        CHECK_EQ(ctx, wrong, 0u);
        if (hole)
        {
            CHECK(ctx, holeChecked > 20u);
            CHECK_EQ(ctx, holeWrong, 0u);
        }

        // Upsampling at full resolution (pbr_gi.hlsl): GI texture, white
        // fallback, flag off.
        for (int variant = 0; variant < (hole ? 1 : 3); ++variant)
        {
            setFrame(variant == 2 ? 0u : sc::kSurfaceCacheShadeFlagEnabled);
            ID3D11ShaderResourceView* srvs[22] = {};
            srvs[8] = depthSrv.Get();
            srvs[21] = variant == 1 ? whiteSrv.Get() : giSrv.Get();
            command->PSSetShaderResources(0u, 22u, srvs);
            draw(upsamplePs.Get(), outRtv.Get(), kW, kH);
            command->PSSetShaderResources(0u, 22u, noSrvs);
            std::vector<uint8_t> outBytes;
            CHECK(ctx, readTexture(outTex.Get(), kW, kH, DXGI_FORMAT_R32G32B32A32_FLOAT, 16u, outBytes));
            if (outBytes.empty())
                return;
            const float* o = reinterpret_cast<const float*>(outBytes.data());
            uint32_t applied = 0u, notApplied = 0u, upWrong = 0u, surfaces = 0u, grazing = 0u, checked = 0u, outside = 0u;
            double upMaxRel = 0.0;
            for (uint32_t y = 0u; y < kH; ++y)
                for (uint32_t x = 0u; x < kW; ++x)
                {
                    const float* t = o + (y * kW + x) * 4u;
                    if (depth[y * kW + x] <= 0.f)
                        continue;
                    ++surfaces;
                    if (t[3] < -0.25f)
                    {
                        ++notApplied;
                        continue;
                    }
                    ++applied;
                    const Vec3 p = hitPos[y * kW + x];
                    if ((p - camera).Length() > 50.f || (hole && std::fabs(p.x) < 4.f))
                        continue;
                    if (!hasMatchingTap(x, y))
                    {
                        ++grazing;
                        continue;
                    }
                    const Vec3 e = linearE(p);
                    const double rel = std::max({ std::fabs(t[0] - e.x) / e.x, std::fabs(t[1] - e.y) / e.y,
                                                  std::fabs(t[2] - e.z) / e.z });
                    upMaxRel = std::max(upMaxRel, rel);
                    ++checked;
                    // No extrapolation, no foreign value: within the range of the taps the
                    // shader may use (depth within twice the tolerance).
                    {
                        const float d = Vec3::Dot(p - camera, forward);
                        const int32_t bx = static_cast<int32_t>(std::floor((static_cast<float>(x) + 0.5f) * 0.5f - 0.5f));
                        const int32_t by = static_cast<int32_t>(std::floor((static_cast<float>(y) + 0.5f) * 0.5f - 0.5f));
                        float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
                        for (int32_t i = 0; i < 4; ++i)
                        {
                            const int32_t qx = std::clamp(bx + (i & 1), 0, static_cast<int32_t>(kHalfW) - 1);
                            const int32_t qy = std::clamp(by + (i >> 1), 0, static_cast<int32_t>(kHalfH) - 1);
                            const size_t texel = static_cast<size_t>(qy) * kHalfW + static_cast<size_t>(qx);
                            if (texelDepth[texel] <= 0.f || std::fabs(texelDepth[texel] - d) > 0.2f * d)
                                continue;
                            const float* h = reinterpret_cast<const float*>(giBytes.data()) + texel * 4u;
                            for (int ch = 0; ch < 3; ++ch)
                            {
                                lo[ch] = std::min(lo[ch], h[ch]);
                                hi[ch] = std::max(hi[ch], h[ch]);
                            }
                        }
                        for (int ch = 0; ch < 3; ++ch)
                            if (t[ch] < lo[ch] - 2e-3f || t[ch] > hi[ch] + 2e-3f)
                            {
                                ++outside;
                                break;
                            }
                    }
                    if (rel > 0.02 && ++upWrong <= 4u)
                        std::fprintf(stdout, "  # test_gi.cpp: upsampled pixel %u,%u at (%.2f, %.2f, %.2f): %.4f %.4f %.4f, expected %.4f %.4f %.4f\n",
                                     x, y, p.x, p.y, p.z, t[0], t[1], t[2], e.x, e.y, e.z);
                }
            const char* names[3] = { "GI texture", "white fallback", "flag off" };
            std::fprintf(stdout, "  # test_gi.cpp: WARP upsampling (%s, %s): %u of %u surface pixels applied, "
                                 "max rel. error %.5f, %u of %u beyond 2 %%, %u outside the tap range, "
                                 "%u at grazing angles without a matching tap\n",
                         hole ? "with hole" : "full cache", names[variant], applied, surfaces, upMaxRel, upWrong, checked,
                         outside, grazing);
            if (variant == 0)
            {
                // Edges of the sky may fall back; the floor itself must take the GI.
                CHECK(ctx, applied * 100u >= surfaces * 97u);
                CHECK(ctx, checked > (hole ? 1000u : 5000u));
                CHECK_EQ(ctx, outside, 0u);
                CHECK(ctx, upMaxRel < 0.1);
                // Bilinear in screen space between half-resolution rows: exact enough
                // except on the floor far away at a grazing angle (the run with the
                // hole checks only that part, beyond |x| = 4 m).
                if (!hole)
                    CHECK(ctx, upWrong * 100u <= checked * 5u);
            }
            else
            {
                CHECK_EQ(ctx, applied, 0u);
            }
        }
    }
#else
    (void)ctx;
    std::fprintf(stdout, "  # test_gi.cpp: no DX11 backend, WARP apply skipped\n");
#endif
}


// KromGiSpecularScale (pbr_gi.hlsl) on WARP: the environment reflection keeps
// its strength where the GI about matches the probe/IBL irradiance, follows the
// ratio where the GI is darker, is never brightened, and strength 0 or a black
// environment leave it alone.
void TestGiSpecularScaleOnWarp(test::TestContext& ctx)
{
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    static const char* const kCs = R"(#include "surface_cache_common.hlsl"
#include "pbr_gi.hlsl"
struct Case { float4 gi; float4 base; };
StructuredBuffer<Case> gCases : register(t0);
RWStructuredBuffer<float> gOut : register(u0);
[numthreads(9, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    const Case c = gCases[id.x];
    gOut[id.x] = KromGiSpecularScale(c.gi.rgb, c.base.rgb, c.gi.w, c.base.w);
}
)";
    struct Case { float gi[4]; float base[4]; };
    // gi rgb + strength, base rgb + roughness; expected
    const Case cases[9] = {
        { { 0.8f, 0.8f, 0.8f, 1.f }, { 1.f, 1.f, 1.f, 0.f } },     // smooth, about equal (noise of the probes) -> 1
        { { 0.25f, 0.25f, 0.25f, 1.f }, { 1.f, 1.f, 1.f, 0.f } },  // a quarter -> 0.25
        { { 0.f, 0.f, 0.f, 1.f }, { 2.f, 2.f, 2.f, 0.f } },        // dark room -> 0
        { { 0.8f, 0.8f, 0.8f, 1.f }, { 1.f, 1.f, 1.f, 0.6f } },    // the same on a rough surface -> 0.8
        { { 0.f, 0.f, 0.f, 0.f }, { 2.f, 2.f, 2.f, 0.f } },        // strength 0 -> 1
        { { 0.f, 0.f, 0.f, 0.5f }, { 2.f, 2.f, 2.f, 0.f } },       // strength 0.5 -> 0.5
        { { 4.f, 4.f, 4.f, 1.f }, { 1.f, 1.f, 1.f, 0.6f } },       // brighter -> 1
        { { 0.f, 1.f, 0.f, 1.f }, { 0.f, 2.f, 0.f, 0.f } },        // luminance ratio -> 0.5
        { { 0.5f, 0.5f, 0.5f, 1.f }, { 0.f, 0.f, 0.f, 0.f } },     // black environment -> 1
    };
    const float expected[9] = { 1.f, 0.25f, 0.f, 0.8f, 1.f, 0.5f, 1.f, 0.5f, 1.f };

    assets::ShaderAsset shader{};
    shader.debugName = "gi_specular_scale_test.cs";
    shader.stage = assets::ShaderStage::Compute;
    shader.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
    shader.entryPoint = "main";
    shader.sourceCode = kCs;
    assets::CompiledShaderArtifact compiled{};
    std::string error;
    const bool compiledOk = ShaderCompiler::CompileForTarget(shader, assets::ShaderTargetProfile::DirectX11_SM5, compiled, &error);
    if (!compiledOk)
        std::fprintf(stderr, "test_gi.cpp: specular scale shader: %s\n", error.c_str());
    CHECK(ctx, compiledOk);
    if (!compiledOk)
        return;

    using Microsoft::WRL::ComPtr;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> command;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                   D3D11_SDK_VERSION, &device, nullptr, &command);
    CHECK(ctx, SUCCEEDED(hr));
    if (FAILED(hr))
        return;
    ComPtr<ID3D11ComputeShader> cs;
    CHECK(ctx, SUCCEEDED(device->CreateComputeShader(compiled.bytecode.data(), compiled.bytecode.size(), nullptr, &cs)));

    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = sizeof(cases);
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    desc.StructureByteStride = sizeof(Case);
    D3D11_SUBRESOURCE_DATA init{ cases, 0u, 0u };
    ComPtr<ID3D11Buffer> in, out, staging;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    bool ok = SUCCEEDED(device->CreateBuffer(&desc, &init, &in)) &&
              SUCCEEDED(device->CreateShaderResourceView(in.Get(), nullptr, &srv));
    desc.ByteWidth = 9u * sizeof(float);
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    desc.StructureByteStride = sizeof(float);
    ok = ok && SUCCEEDED(device->CreateBuffer(&desc, nullptr, &out)) &&
         SUCCEEDED(device->CreateUnorderedAccessView(out.Get(), nullptr, &uav));
    D3D11_BUFFER_DESC stagingDesc{};
    stagingDesc.ByteWidth = 9u * sizeof(float);
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ok = ok && SUCCEEDED(device->CreateBuffer(&stagingDesc, nullptr, &staging));
    CHECK(ctx, ok);
    if (!ok)
        return;
    ID3D11ShaderResourceView* srvs[1] = { srv.Get() };
    ID3D11UnorderedAccessView* uavs[1] = { uav.Get() };
    command->CSSetShader(cs.Get(), nullptr, 0u);
    command->CSSetShaderResources(0u, 1u, srvs);
    command->CSSetUnorderedAccessViews(0u, 1u, uavs, nullptr);
    command->Dispatch(1u, 1u, 1u);
    command->CopyResource(staging.Get(), out.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    CHECK(ctx, SUCCEEDED(command->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)));
    if (!mapped.pData)
        return;
    const float* result = static_cast<const float*>(mapped.pData);
    for (int i = 0; i < 9; ++i)
    {
        if (std::fabs(result[i] - expected[i]) > 1e-4f)
            std::fprintf(stderr, "test_gi.cpp: specular scale case %d: %.5f, expected %.5f\n", i, result[i], expected[i]);
        CHECK(ctx, std::fabs(result[i] - expected[i]) <= 1e-4f);
    }
    command->Unmap(staging.Get(), 0u);
#else
    (void)ctx;
    std::fprintf(stdout, "  # test_gi.cpp: no DX11 backend, WARP specular scale skipped\n");
#endif
}

// ---------------------------------------------------------------------------
// Skinned meshes (collision/SkinnedBvh.hpp)
// ---------------------------------------------------------------------------

struct SkinnedTestMesh
{
    TestMesh mesh;
    std::vector<float> weights;
    std::vector<uint32_t> bones;
};

// A tube along y with three bones, blended over its length.
SkinnedTestMesh MakeSkinnedTube(uint32_t rings = 24u, uint32_t sides = 12u)
{
    SkinnedTestMesh out;
    for (uint32_t r = 0u; r <= rings; ++r)
        for (uint32_t s = 0u; s < sides; ++s)
        {
            const float y = 2.f * static_cast<float>(r) / static_cast<float>(rings);   // 0..2
            const float a = 6.2831853f * static_cast<float>(s) / static_cast<float>(sides);
            out.mesh.positions.insert(out.mesh.positions.end(), { 0.2f * std::cos(a), y, 0.2f * std::sin(a) });
            const uint32_t lower = y < 1.f ? 0u : 1u;
            const float blend = y - static_cast<float>(lower);
            out.bones.insert(out.bones.end(), { lower, std::min(lower + 1u, 2u), 0u, 0u });
            out.weights.insert(out.weights.end(), { 1.f - blend, blend, 0.f, 0.f });
        }
    for (uint32_t r = 0u; r < rings; ++r)
        for (uint32_t s = 0u; s < sides; ++s)
        {
            const uint32_t a = r * sides + s, b = r * sides + (s + 1u) % sides;
            out.mesh.indices.insert(out.mesh.indices.end(), { a, a + sides, b, b, a + sides, b + sides });
        }
    return out;
}

std::vector<Mat4> RandomPose(std::mt19937& rng, size_t bones)
{
    std::uniform_real_distribution<float> angle(-100.f, 100.f), offset(-0.8f, 0.8f), scale(0.6f, 1.6f);
    std::vector<Mat4> pose;
    for (size_t i = 0u; i < bones; ++i)
        pose.push_back(Mat4::TRS(Vec3{ offset(rng), offset(rng), offset(rng) },
                                 Quat::FromEulerDeg(angle(rng), angle(rng), angle(rng)),
                                 Vec3{ scale(rng), scale(rng), scale(rng) }));
    return pose;
}

std::vector<collision::GpuBoneMatrix> ToBones(const std::vector<Mat4>& pose)
{
    std::vector<collision::GpuBoneMatrix> bones;
    for (const Mat4& m : pose)
        bones.push_back(collision::MakeBoneMatrix(m));
    return bones;
}

// What the raster draws: the weighted mean of the bone transforms.
std::vector<collision::BvhTriangle> DrawnTriangles(const SkinnedTestMesh& m, const std::vector<Mat4>& pose)
{
    std::vector<collision::BvhTriangle> out(m.mesh.indices.size() / 3u);
    for (size_t t = 0u; t < out.size(); ++t)
    {
        float* corners[3] = { out[t].v0, out[t].v1, out[t].v2 };
        out[t].primitive = static_cast<uint32_t>(t);
        for (size_t k = 0u; k < 3u; ++k)
        {
            const size_t v = m.mesh.indices[t * 3u + k];
            const Vec3 bind{ m.mesh.positions[v * 3u], m.mesh.positions[v * 3u + 1u], m.mesh.positions[v * 3u + 2u] };
            Vec3 p{ 0.f, 0.f, 0.f };
            bool valid = true;
            for (size_t b = 0u; b < 4u; ++b)
                valid = valid && m.bones[v * 4u + b] < pose.size();
            for (size_t b = 0u; valid && b < 4u; ++b)
                p = p + pose[m.bones[v * 4u + b]].TransformPoint(bind) * m.weights[v * 4u + b];
            if (!valid)
                p = bind;
            corners[k][0] = p.x; corners[k][1] = p.y; corners[k][2] = p.z;
        }
    }
    return out;
}

// Skins and refits on the CPU, as the two kernels do.
void PoseOnCpu(const collision::SkinnedBvhSource& source, const std::vector<collision::GpuBoneMatrix>& bones,
               const SceneBvh& scene, uint32_t instance, std::vector<collision::BvhTriangle>& triangles,
               std::vector<collision::Bvh4Node>& nodes)
{
    const auto& gpu = scene.WideInstances()[instance];
    std::vector<collision::GpuSkinJob> jobs;
    collision::AppendSkinJobs(gpu.blasTriangleOffset, 0u, static_cast<uint32_t>(source.triangles.size()), 0u, 0u,
                              static_cast<uint32_t>(bones.size()), jobs);
    for (const auto& job : jobs)
        collision::SkinTriangles(job, source.vertices.data(), source.triangles.data(), bones.data(), triangles.data());
    std::vector<std::vector<collision::GpuRefitJob>> levels;
    collision::AppendRefitJobs(nodes, gpu.blasNodeOffset, gpu.blasTriangleOffset, levels);
    for (auto level = levels.rbegin(); level != levels.rend(); ++level)
        for (const auto& job : *level)
            collision::RefitWideNode(job, triangles.data(), nodes.data());
}

// Random poses: the box holds the posed mesh, and shadow queries on the refitted
// BLAS find what a brute force over the drawn triangles finds. Visibility
// queries (GI) do not see the instance, and it is in no change list.
void TestSkinnedBvhPoses(test::TestContext& ctx)
{
    std::mt19937 rng(4711u);
    for (int variant = 0; variant < 4; ++variant)
    {
        SkinnedTestMesh m = MakeSkinnedTube();
        size_t boneCount = 3u;
        if (variant == 1)        // weights that do not add up to one
            for (size_t i = 0u; i < m.weights.size(); ++i)
                m.weights[i] *= (i / 4u) % 2u ? 0.5f : 1.3f;
        else if (variant == 2)   // a palette too short for the mesh: those vertices keep the bind pose
            boneCount = 2u;
        else if (variant == 3)   // a far vertex without a triangle must not widen the box
        {
            m.mesh.positions.insert(m.mesh.positions.end(), { 500.f, 500.f, 500.f });
            m.bones.insert(m.bones.end(), { 0u, 0u, 0u, 0u });
            m.weights.insert(m.weights.end(), { 1.f, 0.f, 0.f, 0.f });
        }
        const auto blas = BuildShared(m.mesh);
        const auto source = collision::MakeSkinnedBvhSource(*blas, m.mesh.positions, m.mesh.indices, m.weights, m.bones);
        CHECK(ctx, source != nullptr);
        if (!source)
            return;
        SceneBvh scene;
        size_t mismatches = 0u, hits = 0u, outside = 0u, seenByGi = 0u, listed = 0u;
        for (uint32_t frame = 1u; frame <= 12u; ++frame)
        {
            const std::vector<Mat4> pose = RandomPose(rng, boneCount);
            const auto bones = ToBones(pose);
            auto desc = MakeInstance(1u, blas, Mat4::TRS(Vec3{ 3.f, 1.f, -2.f }, Quat::FromEulerDeg(0.f, 40.f, 0.f), Vec3{ 1.5f, 1.f, 0.7f }));
            desc.flags = collision::kSceneBvhInstanceShadowOnly;
            desc.hasPoseBounds = true;
            desc.poseBounds = collision::PosedBounds(*source, bones);
            const auto drawn = DrawnTriangles(m, pose);
            for (const auto& t : drawn)
                for (const float* p : { t.v0, t.v1, t.v2 })
                {
                    const auto& b = desc.poseBounds;
                    outside += p[0] < b.min.x || p[1] < b.min.y || p[2] < b.min.z ||
                               p[0] > b.max.x || p[1] > b.max.y || p[2] > b.max.z ? 1u : 0u;
                }
            CHECK(ctx, desc.poseBounds.max.x < 50.f);
            scene.Update({ desc });
            listed += scene.Changes().size();
            auto triangles = scene.BlasTriangles();
            auto nodes = scene.WideBlasNodes();
            PoseOnCpu(*source, bones, scene, 0u, triangles, nodes);

            const Mat4 inverse = desc.objectToWorld.Inverse();
            const auto box = scene.InstanceBounds(0u);
            std::uniform_real_distribution<float> unit(0.f, 1.f);
            for (int r = 0; r < 400; ++r)
            {
                const auto inBox = [&] {
                    return Vec3{ box.min.x + (box.max.x - box.min.x) * unit(rng), box.min.y + (box.max.y - box.min.y) * unit(rng),
                                 box.min.z + (box.max.z - box.min.z) * unit(rng) };
                };
                const Vec3 origin = inBox() + Vec3{ 0.f, 8.f, 0.f };
                // Every other ray at a triangle: the tube fills little of its box.
                const auto& aim = drawn[rng() % drawn.size()];
                const Vec3 target = r % 2 ? inBox() : desc.objectToWorld.TransformPoint(
                    Vec3{ aim.v0[0] + aim.v1[0] + aim.v2[0], aim.v0[1] + aim.v1[1] + aim.v2[1],
                          aim.v0[2] + aim.v1[2] + aim.v2[2] } * (1.f / 3.f));
                const Vec3 direction = (target - origin).Normalized();
                const Vec3 lo = inverse.TransformPoint(origin);
                const Vec3 ld = inverse.TransformPoint(origin + direction) - lo;
                float best = 100.f;
                bool expected = false;
                uint32_t nearest = 0u;
                for (const auto& t : drawn)
                {
                    float dist = 0.f, u = 0.f, v = 0.f;
                    if (collision::BvhRayTriangle(t, lo, ld, 0.f, best, dist, u, v))
                    {
                        best = dist;
                        expected = true;
                        nearest = t.primitive;
                    }
                }
                collision::WideBvhHit hit{};
                const bool found = collision::WideBvhTraceContactClosest(
                    scene.WideTlasNodes().data(), static_cast<uint32_t>(scene.WideTlasNodes().size()), nodes.data(),
                    triangles.data(), scene.WideInstances().data(), origin, direction, 0.f, 100.f, hit);
                hits += expected ? 1u : 0u;
                // The same triangle will do: seen almost edge-on, its distance is
                // only as good as the rounding of the ray.
                mismatches += found != expected || (found && triangles[hit.triangle].primitive != nearest &&
                                                    std::fabs(hit.t - best) > 1e-3f) ? 1u : 0u;
                seenByGi += collision::WideBvhTraceAny(
                    scene.WideTlasNodes().data(), static_cast<uint32_t>(scene.WideTlasNodes().size()), nodes.data(),
                    triangles.data(), scene.WideInstances().data(), origin, direction, 0.f, 100.f) ? 1u : 0u;
                SceneRayHit cpu{};
                seenByGi += scene.TraceAny(origin, direction, 0.f, 100.f) ||
                            scene.TraceClosest(origin, direction, 0.f, 100.f, cpu) ? 1u : 0u;
            }
        }
        CHECK(ctx, hits > 2000u);
        CHECK_EQ(ctx, mismatches, static_cast<size_t>(0u));
        CHECK_EQ(ctx, outside, static_cast<size_t>(0u));
        CHECK_EQ(ctx, seenByGi, static_cast<size_t>(0u));
        CHECK_EQ(ctx, listed, static_cast<size_t>(0u));
    }

    // Incomplete skinning data: no source.
    const SkinnedTestMesh m = MakeSkinnedTube(2u, 3u);
    const auto blas = BuildShared(m.mesh);
    CHECK(ctx, !collision::MakeSkinnedBvhSource(*blas, m.mesh.positions, m.mesh.indices, {}, m.bones));
    CHECK(ctx, !collision::MakeSkinnedBvhSource(*blas, m.mesh.positions, m.mesh.indices, m.weights, {}));
}

// Shadow-only switched on and off: for GI the instance goes and comes.
void TestShadowOnlyChangeList(test::TestContext& ctx)
{
    const auto blas = BuildShared(MakeCube(0.5f));
    auto desc = MakeInstance(1u, blas, Mat4::Identity());
    SceneBvh scene;
    scene.Update({ desc });
    CHECK_EQ(ctx, scene.Changes().size(), static_cast<size_t>(1u));
    desc.flags = collision::kSceneBvhInstanceShadowOnly;
    scene.Update({ desc });
    CHECK(ctx, scene.Changes().size() == 1u && scene.Changes()[0].kind == SceneBvhChangeKind::Removed);
    desc.hasPoseBounds = true;
    desc.poseBounds = { Vec3{ -2.f, -2.f, -2.f }, Vec3{ 2.f, 2.f, 2.f } };
    const uint64_t geometry = scene.GeometryVersion();
    scene.Update({ desc });
    CHECK(ctx, scene.Changes().empty());
    CHECK(ctx, scene.GeometryVersion() != geometry);
    CHECK(ctx, scene.InstanceBounds(0u).max.x == 2.f);
    desc.flags = 0u;
    desc.hasPoseBounds = false;
    scene.Update({ desc });
    CHECK(ctx, scene.Changes().size() == 1u && scene.Changes()[0].kind == SceneBvhChangeKind::Added);
    CHECK(ctx, scene.InstanceBounds(0u).max.x == 0.5f);
    desc.flags = collision::kSceneBvhInstanceShadowOnly;
    scene.Update({ desc });
    scene.Update({});
    CHECK(ctx, scene.Changes().empty());
    CHECK_EQ(ctx, scene.InstanceCount(), 0u);
}

// Skinned entities through MeshSceneBvh and the job lists of the pass.
void TestSkinnedMeshSceneBvh(test::TestContext& ctx)
{
    using mesh_renderer::MeshSceneBvh;
    using mesh_renderer::SkinnedSupport;
    namespace sb = engine::renderer::addons::scene_bvh;
    ecs::ComponentMetaRegistry components;
    RegisterCoreComponents(components);
    RegisterMeshRendererComponents(components);
    RegisterAnimationComponents(components);
    ecs::World world(components);
    Scene scene(world);
    assets::AssetRegistry registry;
    const SkinnedTestMesh tube = MakeSkinnedTube();
    auto asset = std::make_unique<assets::MeshAsset>();
    asset->state = assets::AssetState::Loaded;
    auto& body = asset->submeshes.emplace_back();
    body.positions = tube.mesh.positions;
    body.indices = tube.mesh.indices;
    body.boneWeights = tube.weights;
    body.boneIndices = tube.bones;
    auto& rigid = asset->submeshes.emplace_back();   // without weights: drawn rigid
    rigid.positions = MakeCube(0.1f).positions;
    rigid.indices = MakeCube(0.1f).indices;
    const MeshHandle mesh = registry.GetOrAddMesh("tube.mesh", std::move(asset));

    std::mt19937 rng(5u);
    EntityID figures[2];
    for (int i = 0; i < 2; ++i)
    {
        figures[i] = scene.CreateEntity("Figure");
        world.Add<MeshComponent>(figures[i], mesh);
        world.Add<SkinComponent>(figures[i]).bonePalette = RandomPose(rng, 3u);
        scene.SetLocalPosition(figures[i], Vec3{ 4.f * static_cast<float>(i), 0.f, 0.f });
    }
    const EntityID noPose = scene.CreateEntity("No pose");
    world.Add<MeshComponent>(noPose, mesh);
    world.Add<SkinComponent>(noPose);
    scene.PropagateTransforms();

    MeshSceneBvh bvh;
    bvh.Update(world, registry);
    CHECK_EQ(ctx, bvh.MissingCasters().size(), static_cast<size_t>(3u));
    CHECK_EQ(ctx, bvh.BuildingShadowCasters(), 0u);
    CHECK(ctx, bvh.SkinnedCastersSeen());
    bvh.Update(world, registry, nullptr, nullptr, SkinnedSupport::Pending);
    CHECK_EQ(ctx, bvh.BuildingShadowCasters(), 2u);
    CHECK_EQ(ctx, bvh.Scene().InstanceCount(), 0u);
    const auto update = [&] { bvh.Update(world, registry, nullptr, nullptr, SkinnedSupport::Ready); };
    update();
    CHECK_EQ(ctx, bvh.MissingCasters().size(), static_cast<size_t>(1u));   // the one without a pose
    CHECK_EQ(ctx, bvh.BuildingShadowCasters(), 0u);
    CHECK_EQ(ctx, bvh.Scene().InstanceCount(), 4u);
    CHECK(ctx, bvh.Scene().Changes().empty());
    CHECK_EQ(ctx, bvh.SkinnedInstances().size(), static_cast<size_t>(2u));
    CHECK_EQ(ctx, bvh.Bones().size(), static_cast<size_t>(6u));
    if (bvh.SkinnedInstances().size() != 2u)
        return;
    CHECK(ctx, bvh.SkinnedInstances()[0].source == bvh.SkinnedInstances()[1].source);
    CHECK(ctx, bvh.SkinnedInstances()[0].blas != bvh.SkinnedInstances()[1].blas);
    for (const auto& instance : bvh.Scene().Instances())
        CHECK(ctx, (instance.flags & collision::kSceneBvhInstanceShadowOnly) != 0u);

    // Fail an array upload, a dispatch constant and the palette in turn.
    class SkinDevice final : public null_backend::NullDevice
    {
    public:
        int failAfter = -1;
        bool UploadBufferData(BufferHandle handle, const void* data, size_t size, size_t offset = 0u) override
        {
            if (failAfter >= 0 && failAfter-- == 0)
                return false;
            return NullDevice::UploadBufferData(handle, data, size, offset);
        }
    } device;
    CHECK(ctx, device.Initialize(IDevice::DeviceDesc{}));
    sb::SkinnedBvhGpu gpu;
    for (int fail : { 0, 3 })
    {
        device.failAfter = fail;
        CHECK(ctx, !sb::PrepareSkinnedBvh(device, gpu, bvh, 1u));
        CHECK(ctx, !gpu.pending && gpu.entries.empty());
    }
    CHECK(ctx, sb::PrepareSkinnedBvh(device, gpu, bvh, 1u));
    CHECK(ctx, gpu.pending && !gpu.dispatches.empty() && !gpu.dispatches.front().refit && gpu.dispatches.back().refit);
    CHECK_EQ(ctx, gpu.triangleCount, static_cast<uint32_t>(2u * tube.mesh.indices.size() / 3u));
    CHECK(ctx, gpu.dispatches.back().groups == 1u);   // the two roots
    gpu.pending = false;
    update();
    CHECK(ctx, sb::PrepareSkinnedBvh(device, gpu, bvh, 1u) && !gpu.pending);
    const uint64_t pool = bvh.Scene().BlasPoolVersion(), geometry = bvh.Scene().GeometryVersion();
    const BufferHandle jobs = gpu.dispatches.front().constants;
    world.Get<SkinComponent>(figures[1])->bonePalette = RandomPose(rng, 3u);
    update();
    device.failAfter = 0;
    CHECK(ctx, !sb::PrepareSkinnedBvh(device, gpu, bvh, 1u) && !gpu.pending);
    CHECK(ctx, sb::PrepareSkinnedBvh(device, gpu, bvh, 1u) && gpu.pending);
    CHECK(ctx, gpu.dispatches.front().constants == jobs);
    CHECK_EQ(ctx, bvh.Scene().BlasPoolVersion(), pool);
    CHECK(ctx, bvh.Scene().GeometryVersion() != geometry);
    CHECK(ctx, bvh.Scene().Changes().empty());
#if defined(KROM_EXPERIMENT_POSE_REFIT)
    // Palette retry invalidated the reference, so both instances must run.
    CHECK(ctx, !gpu.usePartial);
    gpu.pending = false;
    world.Get<SkinComponent>(figures[1])->bonePalette = RandomPose(rng, 3u);
    update();
    CHECK(ctx, sb::PrepareSkinnedBvh(device, gpu, bvh, 1u) && gpu.pending && gpu.usePartial);
    CHECK(ctx, gpu.selected.size() == 2u && gpu.selected.front() != gpu.selected.back());
    CHECK(ctx, gpu.partial.size() == gpu.dispatches.size() && !gpu.partial.empty());
    if (!gpu.partial.empty())
    {
        CHECK(ctx, gpu.partial.front().groups * 2u == gpu.dispatches.front().groups);
        CHECK(ctx, !gpu.partial.front().refit && gpu.partial.back().refit);
        const auto reused = gpu.partial.front().constants;
        gpu.pending = false;
        world.Get<SkinComponent>(figures[1])->bonePalette = RandomPose(rng, 3u);
        update();
        CHECK(ctx, sb::PrepareSkinnedBvh(device, gpu, bvh, 1u) && gpu.pending && gpu.usePartial);
        CHECK(ctx, !gpu.partial.empty() && gpu.partial.front().constants == reused);
    }
    // A second extraction before dispatch must not lose the first change.
    world.Get<SkinComponent>(figures[0])->bonePalette = RandomPose(rng, 3u);
    update();
    CHECK(ctx, sb::PrepareSkinnedBvh(device, gpu, bvh, 1u) && gpu.pending && !gpu.usePartial);
    gpu.pending = false;
    world.Get<SkinComponent>(figures[0])->bonePalette = RandomPose(rng, 3u);
    update();
    device.failAfter = 1; // bones succeed but new partial constants fail
    CHECK(ctx, sb::PrepareSkinnedBvh(device, gpu, bvh, 1u) && gpu.pending && !gpu.usePartial);
    CHECK(ctx, gpu.partial.empty() && gpu.dispatches.front().constants == jobs);
#endif
    // The pool was uploaded again (bind pose): skin again though nothing moved.
    gpu.pending = false;
    CHECK(ctx, sb::PrepareSkinnedBvh(device, gpu, bvh, 2u) && gpu.pending);
#if defined(KROM_EXPERIMENT_POSE_REFIT)
    CHECK(ctx, !gpu.usePartial && gpu.partial.empty());
#endif

    // One casts no shadow, the other goes.
    world.Get<MeshComponent>(figures[0])->castShadows = false;
    update();
    CHECK_EQ(ctx, bvh.SkinnedInstances().size(), static_cast<size_t>(1u));
    CHECK_EQ(ctx, bvh.Scene().InstanceCount(), 2u);
    CHECK(ctx, sb::PrepareSkinnedBvh(device, gpu, bvh, 2u) && gpu.pending && gpu.entries.size() == 1u);
    world.DestroyEntity(figures[1]);
    scene.PropagateTransforms();
    update();
    CHECK(ctx, bvh.SkinnedInstances().empty() && bvh.Bones().empty());
    CHECK_EQ(ctx, bvh.Scene().InstanceCount(), 0u);
    CHECK(ctx, sb::PrepareSkinnedBvh(device, gpu, bvh, 2u) && !gpu.pending && !gpu.vertices.IsValid() && gpu.dispatches.empty());
#if defined(KROM_EXPERIMENT_POSE_REFIT)
    EntityID crowd[32];
    for (auto& figure : crowd)
    {
        figure = scene.CreateEntity("Crowd");
        world.Add<MeshComponent>(figure, mesh);
        world.Add<SkinComponent>(figure).bonePalette = RandomPose(rng, 3u);
    }
    scene.PropagateTransforms();
    update();
    CHECK(ctx, sb::PrepareSkinnedBvh(device, gpu, bvh, 3u) && gpu.pending && gpu.entries.size() == 32u);
    for (const unsigned moving : { 1u, 8u, 8u, 32u, 1u })
    {
        gpu.pending = false;
        for (unsigned i = 0; i < 32u; i += 32u / moving)
            world.Get<SkinComponent>(crowd[i])->bonePalette = RandomPose(rng, 3u);
        update();
        CHECK(ctx, sb::PrepareSkinnedBvh(device, gpu, bvh, 3u) && gpu.pending);
        CHECK(ctx, gpu.usePartial == (moving < 32u));
        if (moving < 32u)
            CHECK(ctx, std::count(gpu.selected.begin(), gpu.selected.end(), 1u) == moving);
        unsigned skinGroups = 0u;
        for (const auto& job : gpu.usePartial ? gpu.partial : gpu.dispatches)
            if (!job.refit)
                skinGroups += job.groups;
        CHECK(ctx, !gpu.dispatches.empty() && skinGroups * 32u == gpu.dispatches.front().groups * moving);
    }
    sb::ReleaseSkinnedBvh(device, gpu);
#endif
    device.Shutdown();
}

// Both kernels on WARP against the CPU reference.
void TestSkinnedBvhKernelsOnWarp(test::TestContext& ctx)
{
    namespace sb = engine::renderer::addons::scene_bvh;
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    using Microsoft::WRL::ComPtr;
    const SkinnedTestMesh m = MakeSkinnedTube(40u, 16u);
    const auto blas = BuildShared(m.mesh);
    const auto source = collision::MakeSkinnedBvhSource(*blas, m.mesh.positions, m.mesh.indices, m.weights, m.bones);
    CHECK(ctx, source != nullptr);
    if (!source)
        return;
    std::mt19937 rng(99u);
    const auto bones = ToBones(RandomPose(rng, 3u));
    // A neighbour in the pool: offsets are not 0, and it must stay as it is.
    SceneBvh scene;
    scene.Update({ MakeInstance(1u, BuildShared(MakeSphere(8u, 16u, 0.5f)), Mat4::Identity()), MakeInstance(2u, blas, Mat4::Identity()) });
    const uint32_t index = scene.FindInstance(2u);
    const auto instance = scene.WideInstances()[index];
    auto triangles = scene.BlasTriangles();
    auto nodes = scene.WideBlasNodes();
    PoseOnCpu(*source, bones, scene, index, triangles, nodes);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> command;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &command);
    CHECK(ctx, SUCCEEDED(hr));
    if (FAILED(hr))
        return;
    ComPtr<ID3D11ComputeShader> shaders[2];
    for (int i = 0; i < 2; ++i)
    {
        assets::ShaderAsset cs{};
        cs.debugName = i == 0 ? "SkinWarpCS" : "RefitWarpCS";
        cs.stage = assets::ShaderStage::Compute;
        cs.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        cs.entryPoint = "main";
        cs.sourceCode = i == 0 ? sb::kSkinnedBvhSkinCs : sb::kSkinnedBvhRefitCs;
        assets::CompiledShaderArtifact compiled{};
        std::string error;
        const bool ok = ShaderCompiler::CompileForTarget(cs, assets::ShaderTargetProfile::DirectX11_SM5, compiled, &error) &&
            SUCCEEDED(device->CreateComputeShader(compiled.bytecode.data(), compiled.bytecode.size(), nullptr, &shaders[i]));
        if (!ok)
            std::fprintf(stderr, "test_gi.cpp: skinning kernel %d: %s\n", i, error.c_str());
        CHECK(ctx, ok);
        if (!ok)
            return;
    }
    struct Buffer { ComPtr<ID3D11Buffer> buffer; ComPtr<ID3D11ShaderResourceView> srv; ComPtr<ID3D11UnorderedAccessView> uav; };
    const auto make = [&](const auto& data)
    {
        Buffer out;
        const uint32_t stride = sizeof(data[0]);
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(data.size()) * stride;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = stride;
        D3D11_SUBRESOURCE_DATA init{ data.data(), 0u, 0u };
        CHECK(ctx, SUCCEEDED(device->CreateBuffer(&desc, &init, &out.buffer)) &&
                   SUCCEEDED(device->CreateShaderResourceView(out.buffer.Get(), nullptr, &out.srv)) &&
                   SUCCEEDED(device->CreateUnorderedAccessView(out.buffer.Get(), nullptr, &out.uav)));
        return out;
    };
    std::vector<collision::GpuSkinJob> skinJobs;
    collision::AppendSkinJobs(instance.blasTriangleOffset, 0u, static_cast<uint32_t>(source->triangles.size()), 0u, 0u, 3u, skinJobs);
    std::vector<std::vector<collision::GpuRefitJob>> levels;
    collision::AppendRefitJobs(scene.WideBlasNodes(), instance.blasNodeOffset, instance.blasTriangleOffset, levels);
    CHECK(ctx, levels.size() >= 3u);
    std::vector<collision::GpuRefitJob> refitJobs;
    const Buffer vertexBuffer = make(source->vertices), triangleBuffer = make(source->triangles), boneBuffer = make(bones),
                 skinBuffer = make(skinJobs), targetTriangles = make(scene.BlasTriangles()), targetNodes = make(scene.WideBlasNodes());
    const auto dispatch = [&](uint32_t first, uint32_t count, uint32_t groups)
    {
        const uint32_t data[4] = { first, count, 0u, 0u };
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = sizeof(data);
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA init{ data, 0u, 0u };
        ComPtr<ID3D11Buffer> cb;
        CHECK(ctx, SUCCEEDED(device->CreateBuffer(&desc, &init, &cb)));
        command->CSSetConstantBuffers(3u, 1u, cb.GetAddressOf());
        command->Dispatch(groups, 1u, 1u);
    };
    ID3D11UnorderedAccessView* uavs[2] = { targetTriangles.uav.Get(), targetNodes.uav.Get() };
    command->CSSetUnorderedAccessViews(0u, 2u, uavs, nullptr);
    ID3D11ShaderResourceView* views[4] = { vertexBuffer.srv.Get(), triangleBuffer.srv.Get(), boneBuffer.srv.Get(), skinBuffer.srv.Get() };
    command->CSSetShaderResources(0u, 4u, views);
    command->CSSetShader(shaders[0].Get(), nullptr, 0u);
    dispatch(0u, static_cast<uint32_t>(skinJobs.size()), static_cast<uint32_t>(skinJobs.size()));
    command->CSSetShader(shaders[1].Get(), nullptr, 0u);
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    for (auto level = levels.rbegin(); level != levels.rend(); ++level)
    {
        ranges.emplace_back(static_cast<uint32_t>(refitJobs.size()), static_cast<uint32_t>(level->size()));
        refitJobs.insert(refitJobs.end(), level->begin(), level->end());
    }
    const Buffer refitBuffer = make(refitJobs);
    command->CSSetShaderResources(3u, 1u, refitBuffer.srv.GetAddressOf());
    for (const auto& [first, count] : ranges)
        dispatch(first, count, (count + 63u) / 64u);

    const auto read = [&](const Buffer& from, auto& out)
    {
        D3D11_BUFFER_DESC desc{};
        from.buffer->GetDesc(&desc);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0u;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.MiscFlags = 0u;
        ComPtr<ID3D11Buffer> staging;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        CHECK(ctx, SUCCEEDED(device->CreateBuffer(&desc, nullptr, &staging)));
        command->CopyResource(staging.Get(), from.buffer.Get());
        const bool ok = SUCCEEDED(command->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped));
        CHECK(ctx, ok);
        if (!ok)
            return;
        std::memcpy(out.data(), mapped.pData, out.size() * sizeof(out[0]));
        command->Unmap(staging.Get(), 0u);
    };
    std::vector<collision::BvhTriangle> gotTriangles(triangles.size());
    std::vector<collision::Bvh4Node> gotNodes(nodes.size());
    read(targetTriangles, gotTriangles);
    read(targetNodes, gotNodes);
    float worst = 0.f;
    size_t wrong = 0u;
    for (size_t i = 0u; i < triangles.size(); ++i)
    {
        const collision::BvhTriangle &a = triangles[i], &b = gotTriangles[i];
        for (int k = 0; k < 3; ++k)
            worst = std::max({ worst, std::fabs(a.v0[k] - b.v0[k]), std::fabs(a.v1[k] - b.v1[k]), std::fabs(a.v2[k] - b.v2[k]) });
        wrong += a.primitive != b.primitive ? 1u : 0u;
    }
    for (size_t i = 0u; i < nodes.size(); ++i)
        for (int k = 0; k < 4; ++k)
        {
            const collision::Bvh4Node &a = nodes[i], &b = gotNodes[i];
            wrong += a.child[k] != b.child[k] || a.count[k] != b.count[k] ? 1u : 0u;
            worst = std::max({ worst, std::fabs(a.minX[k] - b.minX[k]), std::fabs(a.minY[k] - b.minY[k]), std::fabs(a.minZ[k] - b.minZ[k]),
                               std::fabs(a.maxX[k] - b.maxX[k]), std::fabs(a.maxY[k] - b.maxY[k]), std::fabs(a.maxZ[k] - b.maxZ[k]) });
        }
    CHECK_EQ(ctx, wrong, static_cast<size_t>(0u));
    CHECK(ctx, worst < 1e-5f);
    // The kernels did move something.
    CHECK(ctx, std::memcmp(gotTriangles.data(), scene.BlasTriangles().data(), gotTriangles.size() * sizeof(gotTriangles[0])) != 0);
#else
    (void)ctx;
    std::fprintf(stdout, "  # test_gi.cpp: no DX11 backend, WARP skinning kernels skipped\n");
#endif
}

} // namespace

int RunGiTests()
{
    engine::Debug::MinLevel = engine::LogLevel::Fatal;
    test::TestSuite suite("GI");
    suite.Add("Hash insert with InterlockedCompareExchange on WARP (DX11)", TestHashInsertCompareExchangeDx11)
         .Add("Hash insert compiles to OpAtomicCompareExchange (Vulkan)", TestHashInsertCompareExchangeVulkan)
         .Add("BVH: single triangle", TestBvhSingleTriangle)
         .Add("BVH: cube", TestBvhCube)
         .Add("BVH: grid against brute force", TestBvhGridVsBruteForce)
         .Add("BVH: dragon against brute force, rays per second", TestBvhDragonVsBruteForce)
         .Add("BVH: degenerate triangles and empty meshes", TestBvhDegenerateAndEmpty)
         .Add("Scene BVH: instances with rotation and non-uniform scale", TestSceneBvhInstancesVsBruteForce)
         .Add("Scene BVH: move, refit and rebuild", TestSceneBvhMoveRefitAndRebuild)
         .Add("Scene BVH: many small rotations preserve hits", TestSceneBvhLocalMotion)
         .Add("Scene BVH: parallel preparation preserves GPU buffers", TestParallelWideBvh)
         .Add("Scene BVH: unchanged scene keeps its version", TestSceneBvhUnchangedScene)
         .Add("Scene BVH: stationary GI preserves reflection instances", TestSceneBvhStationaryTlas)
         .Add("Scene BVH: change list for move, add, remove", TestSceneBvhChangeList)
         .Add("Scene BVH: empty scene", TestSceneBvhEmpty)
         .Add("Wide TLAS: rotating instances and skipped uploads", TestWideTlasRotation)
         .Add("Wide BVH: same hits as the binary BVH, fewer nodes", TestWideBvhMatchesBinary)
         .Add("Wide BVH: ray at an instance, same answer as the closest hit", TestWideBvhReaches)
         .Add("Wide BVH: deep trees stay within the stack, no hit lost", TestWideBvhDeepTreesKeepHits)
         .Add("Wide BVH: equal distances order as in the shader", TestWideBvhTiesMatchShader)
         .Add("Wide BVH: deep trees of KROM's builders, no hit lost", TestWideBvhStaggeredBuildsKeepHits)
         .Add("Scene BVH from the ECS (MeshSceneBvh)", TestMeshSceneBvhFromWorld)
         .Add("Scene BVH: shared worlds, flag uploads and last user release", TestSharedSceneBvh)
         .Add("Scene BVH: shadow queries on CPU and WARP", TestShadowQueries)
         .Add("Skinned BVH: random poses against brute force, hidden from GI", TestSkinnedBvhPoses)
         .Add("Skinned BVH: shadow-only instances and the change list", TestShadowOnlyChangeList)
         .Add("Skinned BVH from the ECS, job lists and palette uploads", TestSkinnedMeshSceneBvh)
         .Add("Skinned BVH: skinning and refit kernels on WARP", TestSkinnedBvhKernelsOnWarp)
         .Add("Scene BVH: contact queries hit where the ray enters, on CPU and WARP", TestContactQueries)
         .Add("Contact shadows: screen, hybrid and ray on WARP", TestContactShadowModesOnWarp)
         .Add("Scene BVH timings (1000 / 10000 instances)", TestSceneBvhTimings)
         .Add("Surface cache shaders compile for DX11 and Vulkan", TestSurfaceCacheShadersCompile)
         .Add("Surface cache: gather registration and ownership", TestGatherRegistration)
         .Add("Surface cache: world-space reuse and invalidation", TestSurfaceCacheReuse)
         .Add("Radiance cascades: longer average while the scene rests", TestRadianceCascadesCalm)
         .Add("Surface cache: light changes and packed prefix", TestCacheLightChanges)
         .Add("Surface cache: materials follow their graph", TestScMaterialGraph)
         .Add("Material graph: light that changes with the time", TestMaterialGraphLightAnimated)
         .Add("Surface cache: partition keys and occlusion history at every scale", TestScPartition)
         .Add("Surface cache: bounded hit refresh and rotation", TestScRayDistribution)
         .Add("Surface cache: retention and collision chains under pressure", TestScCachePressure)
         .Add("Surface cache: weighted lamp choice, occlusion and zero contribution", TestScLocalLightChoice)
         .Add("Radiance cascades: temporal ray coverage", TestRcRayCoverage)
         .Add("Radiance cascades: surface taps on slopes and arcs", TestRcSurfaceTaps)
         .Add("Radiance cascades: sparse ray layout and RGB9E5", TestRcRayStorage)
         .Add("Radiance cascades: adaptive far GI and transition", TestAdaptiveFarGi)
         .Add("Radiance cascades: ray prefixes and hemisphere bins", TestRcRayRanges)
         .Add("Radiance cascades: adaptive emitter quadrants and MIS density", TestRcEmitterSampling)
         .Add("Radiance cascades: adaptive light CDF, fallback and probability mass", TestRcLightCdf)
         .Add("Radiance cascades: short-list MIS origin and adaptive fallback", TestRcShortListDensity)
         .Add("Radiance cascades: sizes match the shader, memory bounded", TestRadianceCascadesSizes)
         .Add("Sun shadow: cascades and far shadow add up to full shadow", TestSunShadowFadeKeepsFullShadow)
         .Add("Radiance cascades: phases of the fast mode", TestRadianceCascadesPhases)
         .Add("Adaptive hemisphere: warp of the rays and their weight", TestRcGuideUv)
         .Add("Adaptive hemisphere: same light, less noise at rest", TestAdaptiveHemisphereRest)
         .Add("Adaptive hemisphere: a half and a quarter of the rays", TestAdaptiveHemisphereFewerRays)
         .Add("Adaptive hemisphere: weights of the rays and of listed lamps", TestAdaptiveHemisphereWeights)
         .Add("Adaptive hemisphere: light that appears and goes", TestAdaptiveHemisphereNewLight)
         .Add("Surface cache trace kernel on WARP against the CPU BVH", TestSurfaceCacheTraceOnWarp)
         .Add("Scene BVH alpha test: CPU, wide and WARP against brute force", TestSceneBvhAlphaTest)
         .Add("Scene BVH opacity layers follow the materials", TestAlphaMaterials)
         .Add("Scene BVH opacity survives a second upload of the texture", TestAlphaMaterialsSharedTexture)
         .Add("Scene BVH opacity of material graphs", TestAlphaMaterialsGraphs)
         .Add("Scene BVH opacity of material graphs: edge cases", TestAlphaMaterialsEdges)
         .Add("Scene BVH holes move without waking the scene", TestAnimatedAlpha)
         .Add("Surface cache: mixed TLAS and BLAS traversal on WARP", TestSurfaceCacheMixedTraversal)
         .Add("Surface cache trace kernel on WARP: deep trees, no hit lost", TestWideBvhDeepTreesOnWarp)
         .Add("Emitter selection on WARP: the strongest 64, the same every run", TestEmitterSelectionOnWarp)
         .Add("Radiance cache settles in a closed box (furnace, WARP)", TestSurfaceCacheFurnaceOnWarp)
         .Add("Radiance cache settles with fewer rays than cells (furnace, WARP)", TestSurfaceCacheFurnaceSmallBudgetOnWarp)
         .Add("Radiance cache knows the wall behind the camera (furnace, WARP)", TestSurfaceCacheFurnaceFixedCameraOnWarp)
         .Add("Closed room without light stays black under a bright sky (WARP)", TestSurfaceCacheDarkRoomOnWarp)
         .Add("Closed room larger than the ray length stays black (WARP)", TestSurfaceCacheDarkRoomShortRaysOnWarp)
         .Add("Short rays with nothing ahead still take the sky (WARP)", TestSurfaceCacheOpenSkyShortRaysOnWarp)
         .Add("GI resolve and upsampling: interpolation, holes, fallbacks (WARP)", TestSurfaceCacheApplyOnWarp)
         .Add("Shadow denoiser history: lights, channels, sample position (WARP)", TestShadowDenoiseHistoryOnWarp)
         .Add("GI dims the environment reflection where it is darker (WARP)", TestGiSpecularScaleOnWarp);
    return suite.Run();
}
