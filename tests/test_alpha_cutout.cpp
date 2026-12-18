// =============================================================================
// KROM Engine - tests/test_alpha_cutout.cpp
// The cut-out shape of alpha-tested materials is the same in the image and in
// the shadow map: material graphs, opacity factor, animated shapes.
// =============================================================================
#include "TestFramework.hpp"
#include "LitMaterial.hpp"
#include "NullDevice.hpp"
#include "PbrInstanceBuilder.hpp"
#include "PbrMasterMaterial.hpp"
#include "UnlitMaterial.hpp"
#include "addons/shadow/ShadowAtlasCache.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/PathUtf8.hpp"
#include "renderer/MaterialGraphBinding.hpp"
#include "renderer/MaterialGraphCutout.hpp"
#include "renderer/MaterialSystem.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "renderer/ShaderRuntime.hpp"
#include "renderer/ShaderToolPaths.hpp"
#include "renderer/runtime/MaterialRuntimeBridge.hpp"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <wrl/client.h>
#undef CreateMutex
#undef CreateWindow
#endif

using namespace engine;
using namespace engine::renderer;

namespace {

using Node = assets::MaterialNodeType;
using Graph = assets::MaterialGraph;
using GraphTextures = std::array<TextureHandle, assets::kMaterialGraphMaxTextures>;

Graph MakeGraph(std::vector<assets::MaterialGraphNode> nodes, uint32_t baseColor, uint32_t emissive = 0u)
{
    Graph graph;
    graph.nodes = std::move(nodes);
    graph.baseColor = baseColor;
    graph.emissive = emissive;
    return graph;
}

MaterialHandle AddLit(MaterialSystem& materials, const Graph& graph, TextureHandle albedo, bool alphaTest = true)
{
    const auto compiled = assets::CompileMaterialGraph(graph);
    lit::LitMaterialCreateInfo info{};
    info.name = "CutoutLit";
    info.alphaTest = alphaTest;
    info.materialGraph = compiled.Active();
    const MaterialHandle material = lit::LitMaterial::Register(materials, info);
    if (albedo.IsValid())
        materials.SetTexture(material, "albedo", albedo);
    SetMaterialGraph(materials, material, compiled, GraphTextures{});
    return material;
}

void TestGraphCutoutAnalysis(test::TestContext& ctx)
{
    MaterialSystem materials;
    const TextureHandle albedo = TextureHandle::Make(7u, 1u);
    const auto cutout = [&](const Graph& graph, TextureHandle texture) {
        CHECK(ctx, assets::CompileMaterialGraph(graph).Active());
        return GetMaterialGraphCutout(materials, AddLit(materials, graph, texture));
    };
    const auto is = [&](const MaterialGraphCutout& c, bool active, bool constantAlpha, bool animated) {
        CHECK_EQ(ctx, c.active, active);
        CHECK_EQ(ctx, c.constantAlpha, constantAlpha);
        CHECK_EQ(ctx, c.animated, animated);
    };

    // A plain color changes nothing without an albedo texture; with one it
    // replaces the texture and its alpha.
    const Graph color = MakeGraph({{1, Node::Color}}, 1u);
    is(cutout(color, {}), false, false, false);
    is(cutout(color, albedo), true, true, false);

    // The alpha of a sample passes through the math, not through Separate.
    const Graph leaf = MakeGraph({{1, Node::Texture, 0, 0, {}, {}, "leaf"}}, 1u);
    is(cutout(leaf, {}), true, false, false);
    is(cutout(MakeGraph({{1, Node::Texture, 0, 0, {}, {}, "leaf"}, {2, Node::Color}, {3, Node::Multiply, 1, 2}}, 3u), {}),
       true, false, false);
    is(cutout(MakeGraph({{1, Node::Texture, 0, 0, {}, {}, "leaf"}, {2, Node::Separate, 1}}, 2u), {}), false, false, false);

    // Emission alone, even animated, leaves the shape alone.
    is(cutout(MakeGraph({{1, Node::Time}, {2, Node::Sine, 1}}, 0u, 2u), albedo), false, false, false);

    // Time: scrolled coordinates and a mask that blends two alphas. A graph
    // whose time only reaches the emission or the color stays still.
    Graph scroll = leaf;
    scroll.nodes[0].uvScroll = {0.1f, 0.f};
    is(cutout(scroll, {}), true, false, true);
    is(cutout(MakeGraph({{1, Node::Texture, 0, 0, {}, {}, "leaf"}, {2, Node::Color}, {3, Node::Time},
                         {4, Node::Mix, 1, 2, {1.f, 1.f, 0.5f}, {}, "", 3}}, 4u), {}), true, false, true);
    is(cutout(MakeGraph({{1, Node::Texture, 0, 0, {}, {}, "leaf"}, {2, Node::Time}, {3, Node::Sine, 2}}, 1u, 3u), {}),
       true, false, false);
    is(cutout(MakeGraph({{1, Node::Texture, 0, 0, {}, {}, "leaf"}, {2, Node::Time}, {3, Node::Multiply, 1, 2}}, 3u), {}),
       true, false, false);

    // Links of the material's own coordinates move the albedo texture.
    Graph uv = MakeGraph({{1, Node::Vector2, 0, 0, {2.f, 2.f, 0.f}}}, 0u);
    uv.uvScaleLink = 1u;
    is(cutout(uv, {}), false, false, false);
    is(cutout(uv, albedo), true, false, false);
    Graph timed = MakeGraph({{1, Node::Time}}, 0u);
    timed.uvOffsetLink = 1u;
    is(cutout(timed, albedo), true, false, true);

    // Without alpha test there is no shape; an edit in place is seen.
    is(GetMaterialGraphCutout(materials, AddLit(materials, leaf, {}, false)), false, false, false);
    const MaterialHandle edited = AddLit(materials, color, {});
    is(GetMaterialGraphCutout(materials, edited), false, false, false);
    SetMaterialGraph(materials, edited, assets::CompileMaterialGraph(leaf), GraphTextures{});
    is(GetMaterialGraphCutout(materials, edited), true, false, false);
}

// The shadow pass: which pixel shader variant each material draws with.
void TestShadowPassKeepsGraphCutout(test::TestContext& ctx)
{
    class CaptureDevice final : public null_backend::NullDevice
    {
    public:
        PipelineHandle CreatePipeline(const PipelineDesc& desc) override
        {
            last = desc;
            return NullDevice::CreatePipeline(desc);
        }
        [[nodiscard]] ShaderHandle Stage(ShaderStageMask mask) const
        {
            for (const auto& stage : last.shaderStages)
                if (stage.stage == mask)
                    return stage.handle;
            return ShaderHandle::Invalid();
        }
        PipelineDesc last{};
    };

    const std::filesystem::path cacheDir = std::filesystem::temp_directory_path() /
        ("krom_cutout_variants_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    ShaderCompiler::SetCacheDirectory(cacheDir);
    assets::AssetRegistry registry;
    const auto addShader = [&](const char* path, assets::ShaderStage stage, const char* source) {
        auto asset = std::make_unique<assets::ShaderAsset>();
        asset->debugName = path;
        asset->stage = stage;
        asset->sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        asset->entryPoint = "main";
        asset->sourceCode = source;
        return registry.GetOrAddShader(path, std::move(asset));
    };
    const ShaderHandle vs = addShader("cutout.vs.hlsl", assets::ShaderStage::Vertex,
                                      "float4 main() : SV_Position { return float4(0,0,0,1); }");
    const ShaderHandle ps = addShader("cutout.ps.hlsl", assets::ShaderStage::Fragment,
                                      "float4 main() : SV_Target { return float4(0,0,0,1); }");
    const ShaderHandle shadowVs = addShader("cutout_shadow.vs.hlsl", assets::ShaderStage::Vertex,
                                            "float4 main() : SV_Position { return float4(0,0,0,1); }");
    const ShaderHandle shadowPs = addShader("cutout_shadow.ps.hlsl", assets::ShaderStage::Fragment, "void main() {}");

    MaterialSystem materials;
    const auto add = [&](const char* name, const Graph& graph, bool alphaTest) {
        const auto compiled = assets::CompileMaterialGraph(graph);
        pbr::PbrMasterMaterial::Config config{};
        config.vs = vs;
        config.fs = ps;
        config.shadow = shadowVs;
        config.shadowFs = shadowPs;
        config.materialGraph = compiled.Active();
        auto master = pbr::PbrMasterMaterial::Create(materials, config);
        auto builder = master.CreateInstance(name);
        if (alphaTest)
            builder.AlphaTest(0.5f);
        const MaterialHandle material = builder.Build();
        // The bridge keeps runtime descs of all material systems in one map: an
        // instance could find the one another test left under the same handle.
        MaterialRuntimeBridge::SetRuntimeDesc(materials, material, *MaterialRuntimeBridge::GetRuntimeDesc(
            materials, materials.GetInstance(material)->materialDefinition));
        SetMaterialGraph(materials, material, compiled, GraphTextures{});
        return material;
    };
    const Graph leaf = MakeGraph({{1, Node::Texture, 0, 0, {}, {}, "leaf"}}, 1u);
    const Graph color = MakeGraph({{1, Node::Color}}, 1u);
    const MaterialHandle masked = add("MaskedLeaf", leaf, true);
    const MaterialHandle maskedColor = add("MaskedColor", color, true);
    const MaterialHandle opaque = add("OpaqueLeaf", leaf, false);
    unlit::UnlitMaterialCreateInfo unlitInfo{};
    unlitInfo.name = "MaskedUnlit";
    unlitInfo.vertexShader = vs;
    unlitInfo.fragmentShader = ps;
    unlitInfo.shadowFragmentShader = ps;
    unlitInfo.alphaTest = true;
    const MaterialHandle unlitMasked = unlit::UnlitMaterial::Register(materials, unlitInfo);

    CaptureDevice device;
    CHECK(ctx, device.Initialize(IDevice::DeviceDesc{}));
    ShaderRuntime runtime;
    CHECK(ctx, runtime.Initialize(device));
    runtime.SetAssetRegistry(&registry);
    CHECK(ctx, runtime.PrepareAllShaderAssets());
    const MaterialSystemShaderMaterialSource source(materials);
    const auto cmd = device.CreateCommandList(QueueType::Graphics);
    const auto bind = [&](MaterialHandle material) {
        CHECK(ctx, runtime.PrepareMaterial(source, material));
        device.last = {};
        CHECK(ctx, runtime.BindMaterial(*cmd, source, material, {}, {}, {}, StandardRenderPasses::Shadow()));
        return device.Stage(ShaderStageMask::Fragment);
    };
    const ShaderVariantFlag shadow = ShaderVariantFlag::ShadowPass | ShaderVariantFlag::Instanced;
    const ShaderVariantFlag cut = shadow | ShaderVariantFlag::AlphaTest;
    const auto variant = [&](ShaderHandle asset, ShaderVariantFlag flags) {
        return runtime.GetOrCreateVariant(asset, ShaderPassType::Shadow, flags);
    };

    const ShaderHandle withGraph = variant(shadowPs, cut | ShaderVariantFlag::MaterialGraph);
    const ShaderHandle withoutGraph = variant(shadowPs, cut);
    CHECK(ctx, withGraph.IsValid() && withGraph != withoutGraph);
    CHECK_EQ(ctx, bind(masked), withGraph);
    // The vertex stage has no graph code: no second variant for it.
    CHECK_EQ(ctx, device.Stage(ShaderStageMask::Vertex), variant(shadowVs, cut));
    CHECK_EQ(ctx, bind(maskedColor), withoutGraph);
    CHECK(ctx, !bind(opaque).IsValid());
    CHECK_EQ(ctx, bind(unlitMasked), variant(ps, ShaderVariantFlag::ShadowPass | ShaderVariantFlag::AlphaTest));
    // Opaque shadow variants never carry the graph flag.
    CHECK_EQ(ctx, variant(shadowVs, shadow | ShaderVariantFlag::MaterialGraph), variant(shadowVs, shadow));

    // The editor changes graphs in place: the next draw takes the other variant.
    SetMaterialGraph(materials, maskedColor, assets::CompileMaterialGraph(leaf), GraphTextures{});
    materials.SetFloat(maskedColor, "alphaCutoff", 0.4f);
    CHECK(ctx, runtime.PrepareMaterial(source, maskedColor));
    (void)bind(maskedColor);
    const MaterialGpuState* state = runtime.GetMaterialState(maskedColor);
    const MaterialGpuState* reference = runtime.GetMaterialState(masked);
    const auto shadowPipeline = [](const MaterialGpuState* s) {
        for (const auto& [key, pipeline] : s->resolvedPipelines)
            if ((key & 0xFFFFu) == StandardRenderPasses::Shadow().value)
                return pipeline;
        return PipelineHandle::Invalid();
    };
    CHECK(ctx, state && reference && shadowPipeline(state).IsValid());
    if (state && reference)
        CHECK_EQ(ctx, shadowPipeline(state), shadowPipeline(reference));

    runtime.Shutdown();
    device.Shutdown();
    ShaderCompiler::SetCacheDirectory({});
    std::error_code ec;
    std::filesystem::remove_all(cacheDir, ec);
}

// Shadow tiles are kept while nothing changes; an animated shape changes.
void TestAnimatedCutoutIsNotCached(test::TestContext& ctx)
{
    using namespace engine::addons::shadow;
    MaterialSystem materials;
    Graph leaf = MakeGraph({{1, Node::Texture, 0, 0, {}, {}, "leaf"}}, 1u);
    const MaterialHandle still = AddLit(materials, leaf, {});
    leaf.nodes[0].uvScroll = {0.1f, 0.f};
    const MaterialHandle moving = AddLit(materials, leaf, {});
    const MaterialHandle movingOpaque = AddLit(materials, leaf, {}, false);

    RenderQueue queue;
    queue.objectConstants.resize(1u);
    DrawList casters;
    casters.passId = StandardRenderPasses::Shadow();
    DrawItem item{};
    item.entity = EntityID::Make(1u, 1u);
    item.mesh = MeshHandle::Make(1u, 1u);
    casters.items.push_back(item);
    const math::Mat4 view = math::Mat4::OrthoRH(-5.f, 5.f, -5.f, 5.f, 0.1f, 20.f);
    const auto check = [&](MaterialHandle material, bool cached) {
        casters.items[0].material = material;
        CHECK_EQ(ctx, ComputeShadowTileSignature(view, 0u, 0u, 512u, casters, queue, &materials, false).cacheable, cached);
        ShadowCasterMotionTracker tracker;
        DrawList statics, dynamics;
        for (uint64_t frame = 1u; frame <= ShadowCasterMotionTracker::kStillFrames + 2u; ++frame)
            (void)tracker.Classify(casters, queue, &materials, frame, statics, dynamics);
        CHECK_EQ(ctx, statics.items.size(), size_t(cached ? 1 : 0));
    };
    check(still, true);
    check(moving, false);
    check(movingOpaque, true);
}

void TestShadowCutoutShadersCompile(test::TestContext& ctx)
{
    const bool haveDxc = !FindShaderTool(ShaderTool::Dxc).path.empty();
    for (const char* file : {"shadow.ps.hlsl", "shadow_pbr.ps.hlsl", "quad_unlit.ps.hlsl"})
    {
        assets::ShaderAsset asset{};
        asset.debugName = file;
        asset.stage = assets::ShaderStage::Fragment;
        asset.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        asset.resolvedPath = PathToUtf8(PathFromUtf8(KROM_SOURCE_DIR) / "shaders" / file);
        for (const auto target : {assets::ShaderTargetProfile::DirectX11_SM5, assets::ShaderTargetProfile::Vulkan_SPIRV})
        {
            if (target == assets::ShaderTargetProfile::Vulkan_SPIRV && !haveDxc)
                continue;
            for (const auto graph : {ShaderVariantFlag::None, ShaderVariantFlag::MaterialGraph})
            {
                assets::CompiledShaderArtifact artifact{};
                std::string error;
                const bool ok = ShaderCompiler::CompileVariant(asset, target,
                    ShaderVariantFlag::ShadowPass | ShaderVariantFlag::AlphaTest | graph, artifact, &error);
                if (!ok)
                    std::fprintf(stderr, "Shadow cutout %s (%s): %s\n", file, ShaderCompiler::ToString(target), error.c_str());
                CHECK(ctx, ok);
            }
        }
    }
}

#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
using Microsoft::WRL::ComPtr;

constexpr uint32_t kTargetSize = 32u;

// Draws a full-screen triangle with a production pixel shader on WARP and
// reads back which pixels it kept.
class CoverageRenderer
{
public:
    bool Initialize()
    {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                     &m_device, nullptr, &m_context)))
            return false;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = desc.Height = kTargetSize;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1u;
        desc.Format = DXGI_FORMAT_D32_FLOAT;
        desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &m_depth)) ||
            FAILED(m_device->CreateDepthStencilView(m_depth.Get(), nullptr, &m_dsv)))
            return false;
        desc.BindFlags = 0u;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &m_readback)))
            return false;
        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
        sampler.MaxLOD = D3D11_FLOAT32_MAX;
        D3D11_RASTERIZER_DESC raster{};
        raster.FillMode = D3D11_FILL_SOLID;
        raster.CullMode = D3D11_CULL_NONE;
        raster.DepthClipEnable = TRUE;
        // PerFrame: zero but for the time (timeData.x, behind 4 matrices and 3 vectors).
        std::vector<float> frame(16384u, 0.f);
        frame[4u * 16u + 3u * 4u] = 1.f;
        return SUCCEEDED(m_device->CreateSamplerState(&sampler, &m_sampler)) &&
               SUCCEEDED(m_device->CreateRasterizerState(&raster, &m_raster)) &&
               (m_perFrame = Buffer(frame.data(), static_cast<uint32_t>(frame.size() * sizeof(float)))) != nullptr;
    }

    // 8x8 texels, the alpha from a function of the position.
    template<class F>
    ComPtr<ID3D11ShaderResourceView> Texture(F alphaAt)
    {
        std::array<math::Vec4, 64> texels{};
        for (uint32_t i = 0u; i < 64u; ++i)
            texels[i] = {1.f, 1.f, 1.f, alphaAt(i % 8u, i / 8u)};
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = desc.Height = 8u;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1u;
        desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA data{texels.data(), 8u * sizeof(math::Vec4), 0u};
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> view;
        if (SUCCEEDED(m_device->CreateTexture2D(&desc, &data, &texture)))
            (void)m_device->CreateShaderResourceView(texture.Get(), nullptr, &view);
        return view;
    }

    // `varyings`: the members of the shader's PSInput in their order, `fill` sets them.
    bool Draw(const char* file, ShaderVariantFlag flags, const std::string& varyings, const std::string& fill,
              const std::vector<uint8_t>& perMaterial, ID3D11ShaderResourceView* albedo,
              ID3D11ShaderResourceView* graphTexture, std::vector<bool>& out)
    {
        assets::ShaderAsset vs{}, ps{};
        vs.debugName = "CutoutCoverageVS";
        vs.stage = assets::ShaderStage::Vertex;
        ps.debugName = file;
        ps.stage = assets::ShaderStage::Fragment;
        vs.sourceLanguage = ps.sourceLanguage = assets::ShaderSourceLanguage::HLSL;
        ps.resolvedPath = PathToUtf8(PathFromUtf8(KROM_SOURCE_DIR) / "shaders" / file);
        vs.sourceCode = "struct V { float4 p : SV_POSITION; " + varyings + " };\n"
            "V main(uint id : SV_VertexID) { V o = (V)0; float2 c = float2(id == 2 ? 2 : 0, id == 1 ? 2 : 0);\n"
            "o.p = float4(c * 2 - 1, 0.5, 1); " + fill + " return o; }";
        assets::CompiledShaderArtifact vsCode{}, psCode{};
        std::string error;
        if (!ShaderCompiler::CompileForTarget(vs, assets::ShaderTargetProfile::DirectX11_SM5, vsCode, &error) ||
            !ShaderCompiler::CompileVariant(ps, assets::ShaderTargetProfile::DirectX11_SM5, flags, psCode, &error))
        {
            std::fprintf(stderr, "Cutout coverage %s: %s\n", file, error.c_str());
            return false;
        }
        ComPtr<ID3D11VertexShader> vertex;
        ComPtr<ID3D11PixelShader> pixel;
        const ComPtr<ID3D11Buffer> material = Buffer(perMaterial.data(), static_cast<uint32_t>(perMaterial.size()));
        if (!material ||
            FAILED(m_device->CreateVertexShader(vsCode.bytecode.data(), vsCode.bytecode.size(), nullptr, &vertex)) ||
            FAILED(m_device->CreatePixelShader(psCode.bytecode.data(), psCode.bytecode.size(), nullptr, &pixel)))
            return false;
        ID3D11Buffer* buffers[] = {m_perFrame.Get(), nullptr, material.Get()};
        m_context->PSSetConstantBuffers(0u, 3u, buffers);
        m_context->PSSetSamplers(0u, 1u, m_sampler.GetAddressOf());
        m_context->PSSetShaderResources(0u, 1u, &albedo);
        m_context->PSSetShaderResources(13u, 1u, &graphTexture);
        m_context->VSSetShader(vertex.Get(), nullptr, 0u);
        m_context->PSSetShader(pixel.Get(), nullptr, 0u);
        m_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_context->RSSetState(m_raster.Get());
        const D3D11_VIEWPORT viewport{0.f, 0.f, float(kTargetSize), float(kTargetSize), 0.f, 1.f};
        m_context->RSSetViewports(1u, &viewport);
        m_context->ClearDepthStencilView(m_dsv.Get(), D3D11_CLEAR_DEPTH, 1.f, 0u);
        m_context->OMSetRenderTargets(0u, nullptr, m_dsv.Get());
        m_context->Draw(3u, 0u);
        m_context->OMSetRenderTargets(0u, nullptr, nullptr);
        m_context->CopyResource(m_readback.Get(), m_depth.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(m_context->Map(m_readback.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)))
            return false;
        out.clear();
        for (uint32_t y = 0u; y < kTargetSize; ++y)
        {
            const auto* row = reinterpret_cast<const float*>(static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch);
            for (uint32_t x = 0u; x < kTargetSize; ++x)
                out.push_back(row[x] < 0.75f);
        }
        m_context->Unmap(m_readback.Get(), 0u);
        return true;
    }

private:
    ComPtr<ID3D11Buffer> Buffer(const void* data, uint32_t size)
    {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = (size + 15u) & ~15u;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        std::vector<uint8_t> bytes(desc.ByteWidth, uint8_t{0u});
        std::memcpy(bytes.data(), data, size);
        const D3D11_SUBRESOURCE_DATA initial{bytes.data(), 0u, 0u};
        ComPtr<ID3D11Buffer> buffer;
        (void)m_device->CreateBuffer(&desc, &initial, &buffer);
        return buffer;
    }

    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    ComPtr<ID3D11Texture2D> m_depth, m_readback;
    ComPtr<ID3D11DepthStencilView> m_dsv;
    ComPtr<ID3D11SamplerState> m_sampler;
    ComPtr<ID3D11RasterizerState> m_raster;
    ComPtr<ID3D11Buffer> m_perFrame;
};

// The shaders of the image and of the shadow map keep the same pixels.
void TestImageAndShadowCutTheSamePixels(test::TestContext& ctx)
{
    CoverageRenderer renderer;
    const bool ready = renderer.Initialize();
    CHECK(ctx, ready);
    if (!ready)
        return;
    // Different, asymmetric shapes, so a wrong texture or coordinate shows.
    const auto albedo = renderer.Texture([](uint32_t x, uint32_t y) { return x < 3u || y < 2u ? 1.f : 0.f; });
    const auto leaf = renderer.Texture([](uint32_t x, uint32_t y) { return x > y ? 1.f : 0.f; });
    const auto steps = renderer.Texture([](uint32_t x, uint32_t) { return float(x) / 7.f; });
    const TextureHandle bound = TextureHandle::Make(7u, 1u);

    struct Template
    {
        const char *image, *shadow;
        const char *imageVaryings, *shadowVaryings;
    };
    const Template pbrTemplate{"pbr_lit.ps.hlsl", "shadow_pbr.ps.hlsl",
        "float3 w : TEXCOORD1; float3 n : TEXCOORD2; float4 t : TEXCOORD3; float2 uv : TEXCOORD0; "
        "float3 l : TEXCOORD4; float2 m : TEXCOORD5; nointerpolation float3 o : TEXCOORD6;",
        "float2 uv : TEXCOORD0; float3 l : TEXCOORD1; float2 m : TEXCOORD2; float3 w : TEXCOORD3;"};
    const Template litTemplate{"lit.ps.hlsl", "shadow.ps.hlsl",
        "float3 w : TEXCOORD1; float3 n : TEXCOORD2; float2 uv : TEXCOORD0; float4 t : TEXCOORD4;",
        "float2 uv : TEXCOORD0; float3 w : TEXCOORD1;"};
    const Template unlitTemplate{"quad_unlit.ps.hlsl", "quad_unlit.ps.hlsl",
        "float3 w : TEXCOORD1; float3 n : TEXCOORD2; float2 uv : TEXCOORD0;",
        "float3 w : TEXCOORD1; float3 n : TEXCOORD2; float2 uv : TEXCOORD0;"};

    MaterialSystem materials;
    const auto compare = [&](const char* name, const Template& shaders, MaterialHandle material,
                             ID3D11ShaderResourceView* albedoView) {
        const ShaderVariantFlag cut = ShaderVariantFlag::AlphaTest;
        const bool graph = HasFlag(MaterialRuntimeBridge::BuildShaderVariantFlags(materials, material),
                                   ShaderVariantFlag::MaterialGraph);
        const bool shadowGraph = GetMaterialGraphCutout(materials, material).active;
        const ShaderVariantFlag none = ShaderVariantFlag::None;
        const bool pbrShaders = &shaders == &pbrTemplate;
        const std::string fill = std::string("o.uv = c; o.w = float3(c, 0);") + (pbrShaders ? " o.m = c;" : "");
        const std::vector<uint8_t>& constants = materials.GetCBData(material);
        std::vector<bool> image, shadow;
        const bool drawn =
            renderer.Draw(shaders.image, cut | ShaderVariantFlag::DepthPrepass | ShaderVariantFlag::BaseColorMap |
                          (graph ? ShaderVariantFlag::MaterialGraph : none), shaders.imageVaryings, fill,
                          constants, albedoView, leaf.Get(), image) &&
            renderer.Draw(shaders.shadow, cut | ShaderVariantFlag::ShadowPass |
                          (shadowGraph ? ShaderVariantFlag::MaterialGraph : none), shaders.shadowVaryings, fill,
                          constants, albedoView, leaf.Get(), shadow);
        CHECK(ctx, drawn);
        if (!drawn)
            return size_t{0};
        size_t kept = 0u, different = 0u;
        for (size_t i = 0u; i < image.size(); ++i)
        {
            kept += image[i] ? 1u : 0u;
            different += image[i] != shadow[i] ? 1u : 0u;
        }
        if (different != 0u)
            std::fprintf(stderr, "Cutout %s: %zu of %zu pixels differ\n", name, different, image.size());
        CHECK_EQ(ctx, different, size_t(0));
        CHECK(ctx, kept > 0u && kept < image.size());
        return kept;
    };
    const auto addPbr = [&](const Graph& graph, TextureHandle texture) {
        const auto compiled = assets::CompileMaterialGraph(graph);
        pbr::PbrMasterMaterial::Config config{};
        config.materialGraph = compiled.Active();
        auto master = pbr::PbrMasterMaterial::Create(materials, config);
        const MaterialHandle material = master.CreateInstance("CutoutPbr").AlphaTest(0.5f).Build();
        if (texture.IsValid())
            materials.SetTexture(material, "albedo", texture);
        SetMaterialGraph(materials, material, compiled, GraphTextures{});
        return material;
    };
    const auto addUnlit = [&](const Graph& graph, float opacity, TextureHandle texture) {
        const auto compiled = assets::CompileMaterialGraph(graph);
        unlit::UnlitMaterialCreateInfo info{};
        info.alphaTest = true;
        info.alphaCutoff = 0.4f;
        info.opacityFactor = opacity;
        info.enableBaseColorMap = true;
        info.materialGraph = compiled.Active();
        const MaterialHandle material = unlit::UnlitMaterial::Register(materials, info);
        if (texture.IsValid())
            materials.SetTexture(material, "albedo", texture);
        SetMaterialGraph(materials, material, compiled, GraphTextures{});
        return material;
    };

    Graph tiled = MakeGraph({{1, Node::Texture, 0, 0, {}, {}, "leaf"}}, 1u);
    tiled.nodes[0].uvScale = {2.f, 1.f};
    tiled.nodes[0].uvScroll = {0.25f, 0.f};
    Graph uv = MakeGraph({{1, Node::Vector2, 0, 0, {2.f, 3.f, 0.f}}}, 0u);
    uv.uvScaleLink = 1u;
    Graph emissive = MakeGraph({{1, Node::Color}}, 0u, 1u);

    (void)compare("pbr graph texture", pbrTemplate, addPbr(tiled, bound), albedo.Get());
    (void)compare("pbr graph coordinates", pbrTemplate, addPbr(uv, bound), albedo.Get());
    (void)compare("pbr emissive graph", pbrTemplate, addPbr(emissive, bound), albedo.Get());
    (void)compare("lit graph texture", litTemplate, AddLit(materials, tiled, bound), albedo.Get());
    (void)compare("lit graph coordinates", litTemplate, AddLit(materials, uv, bound), albedo.Get());
    (void)compare("unlit graph texture", unlitTemplate, addUnlit(tiled, 0.9f, bound), albedo.Get());
    // The opacity factor moves the edge of an unlit material too.
    const size_t full = compare("unlit", unlitTemplate, addUnlit({}, 1.f, bound), steps.Get());
    const size_t half = compare("unlit opacity", unlitTemplate, addUnlit({}, 0.5f, bound), steps.Get());
    CHECK(ctx, half < full);
}
#endif

} // namespace

int RunAlphaCutoutTests()
{
    test::TestSuite suite("AlphaCutout");
    suite.Add("Graphs that shape the cutout", TestGraphCutoutAnalysis)
        .Add("Shadow pass keeps the graph where it cuts", TestShadowPassKeepsGraphCutout)
        .Add("Animated cutouts are not cached", TestAnimatedCutoutIsNotCached)
        .Add("Shadow cutout shaders compile", TestShadowCutoutShadersCompile);
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    suite.Add("Image and shadow cut the same pixels", TestImageAndShadowCutTheSamePixels);
#endif
    return suite.Run();
}
