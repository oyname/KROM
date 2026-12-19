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
#include "addons/scene_bvh/AlphaMaterials.hpp"
#include "addons/shadow/ShadowAtlasCache.hpp"
#include "assets/AssetRegistry.hpp"
#include "core/PathUtf8.hpp"
#include "renderer/MaterialGraphBinding.hpp"
#include "renderer/MaterialGraphCutout.hpp"
#include "renderer/MaterialGraphOpacity.hpp"
#include "renderer/MaterialSystem.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "renderer/ShaderRuntime.hpp"
#include "renderer/ShaderToolPaths.hpp"
#include "renderer/runtime/MaterialRuntimeBridge.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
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

// Which way a graph's opacity takes to the rays, and with which values.
void TestGraphOpacityAnalysis(test::TestContext& ctx)
{
    using Source = MaterialGraphOpacity::Source;
    MaterialSystem materials;
    const auto values = [&](const Graph& graph, bool box = false) {
        CHECK(ctx, assets::CompileMaterialGraph(graph).Active());
        const MaterialHandle material = AddLit(materials, graph, TextureHandle::Make(7u, 1u));
        MaterialGraphValues v = ReadMaterialGraphValues(*materials.GetInstance(material));
        v.boxProjection = box;
        return v;
    };
    const auto isNear = [](float a, float b) { return std::fabs(a - b) < 1e-4f; };
    const auto isTexture = [&](const MaterialGraphOpacity& o, float sx, float sy, float ox, float oy) {
        CHECK(ctx, o.source == Source::Texture);
        CHECK(ctx, isNear(o.uvScale.x, sx) && isNear(o.uvScale.y, sy) && isNear(o.uvOffset.x, ox) && isNear(o.uvOffset.y, oy));
    };
    const auto leafNode = [](uint32_t id, uint32_t uv = 0u) { return assets::MaterialGraphNode{id, Node::Texture, uv, 0, {}, {}, "leaf"}; };

    // Tiling and offset of the node; a color on top changes nothing.
    Graph tiled = MakeGraph({leafNode(1), {2, Node::Color}, {3, Node::Multiply, 1, 2}}, 3u);
    tiled.nodes[0].uvScale = {2.f, 3.f};
    tiled.nodes[0].uvOffset = {0.25f, -0.5f};
    isTexture(EvaluateMaterialGraphOpacity(values(tiled), 5.f), 2.f, 3.f, 0.25f, -0.5f);
    CHECK(ctx, !EvaluateMaterialGraphOpacity(values(tiled), 5.f).animated);
    // Coordinates through math: ((uv * (4, 2)) + 0.5) * node scale 2.
    Graph math = MakeGraph({{1, Node::UV, 0, 0, {4.f, 2.f, 0.f}}, {2, Node::Value, 0, 0, {0.5f, 0.f, 0.f}},
                            {3, Node::Add, 1, 2}, leafNode(4, 3)}, 4u);
    math.nodes[3].uvScale = {2.f, 2.f};
    isTexture(EvaluateMaterialGraphOpacity(values(math), 0.f), 8.f, 4.f, 1.f, 1.f);
    // The material's own transform.
    Graph direct = MakeGraph({{1, Node::Vector2, 0, 0, {2.f, 5.f, 0.f}}}, 0u);
    direct.uvScaleLink = 1u;
    const MaterialGraphOpacity linked = EvaluateMaterialGraphOpacity(values(direct), 0.f);
    isTexture(linked, 2.f, 5.f, 0.f, 0.f);
    CHECK_EQ(ctx, linked.slot, kGraphOpacityAlbedo);

    // Scrolling: the offset of the moment, kept small; also where the offset or
    // the scale follow the time some other way.
    Graph scroll = MakeGraph({leafNode(1)}, 1u);
    scroll.nodes[0].uvScroll = {0.1f, -0.2f};
    const MaterialGraphOpacity moved = EvaluateMaterialGraphOpacity(values(scroll), 12.f);
    isTexture(moved, 1.f, 1.f, 0.2f, 0.6f);
    CHECK(ctx, moved.animated && !moved.animatedLevel);
    Graph sway = MakeGraph({{1, Node::Time}, {2, Node::Sine, 1}, leafNode(3)}, 3u);
    sway.nodes[2].uvScaleLink = 2u;
    for (const float time : {0.f, 0.25f, 0.75f})
    {
        const MaterialGraphOpacity o = EvaluateMaterialGraphOpacity(values(sway), time);
        const float scale = 0.5f + 0.5f * std::sin(time * 6.2831853f);
        isTexture(o, scale, scale, 0.f, 0.f);
        CHECK(ctx, o.animated);
    }

    // A constant share of the texture moves the threshold only.
    const MaterialGraphOpacity faded = EvaluateMaterialGraphOpacity(values(MakeGraph(
        {leafNode(1), {2, Node::Color}, {3, Node::Mix, 1, 2, {1.f, 1.f, 0.25f}}}, 3u)), 0.f);
    isTexture(faded, 1.f, 1.f, 0.f, 0.f);
    CHECK(ctx, isNear(faded.gain, 0.75f) && isNear(faded.bias, 0.25f));
    const Graph blink = MakeGraph({leafNode(1), {2, Node::Color}, {3, Node::Time}, {4, Node::Mix, 1, 2, {1.f, 1.f, 1.f}, {}, "", 3}}, 4u);
    const MaterialGraphOpacity blinking = EvaluateMaterialGraphOpacity(values(blink), 0.5f);
    CHECK(ctx, blinking.source == Source::Texture && blinking.animated && blinking.animatedLevel);
    CHECK(ctx, isNear(blinking.gain, 0.5f) && isNear(blinking.bias, 0.5f));

    // Two textures: evaluated into a plane, as long as it repeats like the mesh does.
    Graph two = MakeGraph({leafNode(1), leafNode(2), {3, Node::Multiply, 1, 2}}, 3u);
    two.nodes[1].uvScale = {2.f, 3.f};
    MaterialGraphOpacity baked = EvaluateMaterialGraphOpacity(values(two), 0.f);
    CHECK(ctx, baked.source == Source::Baked && baked.repeats);
    two.nodes[1].uvScale = {2.5f, 3.f};
    baked = EvaluateMaterialGraphOpacity(values(two), 0.f);
    CHECK(ctx, baked.source == Source::Baked && !baked.repeats);
    two.nodes[1].uvScroll = {0.1f, 0.f};
    CHECK(ctx, EvaluateMaterialGraphOpacity(values(two), 0.f).source == Source::Unsupported);
    // Coordinates bent by another texture, and exchanged axes.
    CHECK(ctx, EvaluateMaterialGraphOpacity(values(MakeGraph({leafNode(1), {2, Node::Separate, 1}, {3, Node::UV}, {4, Node::Add, 2, 3},
                                                              leafNode(5, 4)}, 5u)), 0.f).source == Source::Baked);
    CHECK(ctx, EvaluateMaterialGraphOpacity(values(MakeGraph({{1, Node::UV}, {2, Node::Separate, 1}, leafNode(3, 2)}, 3u)), 0.f)
                   .source == Source::Baked);
    // The position in the world is not known to a ray's material.
    const MaterialGraphOpacity world = EvaluateMaterialGraphOpacity(values(MakeGraph({{1, Node::Position}, leafNode(2, 1)}, 2u)), 0.f);
    CHECK(ctx, world.source == Source::Unsupported && world.reason[0] != '\0');

    // With a box projection only the plain texture fits; a scaled one is evaluated.
    CHECK(ctx, EvaluateMaterialGraphOpacity(values(MakeGraph({leafNode(1)}, 1u), true), 0.f).source == Source::Texture);
    CHECK(ctx, EvaluateMaterialGraphOpacity(values(tiled, true), 0.f).source == Source::Baked);
    CHECK(ctx, EvaluateMaterialGraphOpacity(values(scroll, true), 0.f).source == Source::Unsupported);

    // The shape alone: colors, emission and unused textures are not part of it.
    Graph red = two, blue = two;
    red.nodes.push_back({4, Node::Color, 0, 0, {1.f, 0.f, 0.f}});
    red.nodes.push_back({5, Node::Multiply, 3, 4});
    red.baseColor = 5u;
    blue = red;
    blue.nodes[3].value = {0.f, 0.f, 1.f};
    uint32_t usedRed = 0u, usedBlue = 0u;
    const MaterialGraphValues a = CanonicalGraphShape(values(red), usedRed), b = CanonicalGraphShape(values(blue), usedBlue);
    CHECK(ctx, SameGraphValues(a, b) && usedRed == 3u && usedBlue == 3u);
    blue.nodes[1].uvScale.x = 4.f;
    CHECK(ctx, !SameGraphValues(a, CanonicalGraphShape(values(blue), usedBlue)));
    // Nodes for the emission alone, before and after the others in the compiled order.
    Graph glowing = scroll;
    glowing.nodes.push_back({2, Node::Color, 0, 0, {1.f, 0.f, 0.f}});
    glowing.nodes.push_back({3, Node::Sine, 2});
    glowing.emissive = 3u;
    const MaterialGraphValues plain = CanonicalGraphShape(values(scroll), usedRed);
    const MaterialGraphValues glow = CanonicalGraphShape(values(glowing), usedBlue);
    CHECK(ctx, SameGraphValues(plain, glow) && usedRed == usedBlue);
    isTexture(EvaluateMaterialGraphOpacity(glow, 12.f), 1.f, 1.f, 0.2f, 0.6f);

    // A texture used only for emission can precede a direct-UV texture.
    Graph displaced = MakeGraph({leafNode(1), {2, Node::Separate, 1}}, 0u);
    displaced.uvOffsetLink = 2u;
    Graph emissive = displaced;
    emissive.nodes.push_back({3, Node::Texture, 0, 0, {}, {}, "glow"});
    emissive.emissive = 3u;
    GraphTextureSlots slots{};
    const auto offsetShape = CanonicalGraphShape(values(displaced), usedRed);
    auto withEmission = values(emissive);
    withEmission.directOffset = {42.f, 42.f};   // overridden by the link
    const auto sameOffset = CanonicalGraphShape(withEmission, usedBlue, &slots);
    CHECK(ctx, SameGraphValues(offsetShape, sameOffset) && usedRed == usedBlue);
    CHECK(ctx, assets::CompileMaterialGraph(emissive).textures[slots[0]] == "leaf");
    withEmission.directScale.x = 2.f;
    CHECK(ctx, !SameGraphValues(offsetShape, CanonicalGraphShape(withEmission, usedBlue)));

    // A sine that nearly repeats does not repeat: the difference decides here.
    Graph nearly = MakeGraph({{1, Node::UV, 0, 0, {0.000009f, 1.f, 0.f}}, {2, Node::Sine, 1, 0, {1.f, 0.f, 0.f}},
                              {3, Node::Remap, 2, 0, {0.f, -10000.f, 10000.f}}, leafNode(4), {5, Node::Color},
                              {6, Node::Mix, 4, 5, {1.f, 1.f, 1.f}, {}, "", 3}}, 6u);
    const MaterialGraphOpacity drifting = EvaluateMaterialGraphOpacity(values(nearly), 0.f);
    CHECK(ctx, drifting.source == Source::Baked && !drifting.repeats);
    nearly.nodes[0].value.x = 50000.5f;
    CHECK(ctx, !EvaluateMaterialGraphOpacity(values(nearly), 0.f).repeats);
    nearly.nodes[0].value.x = 3.f;
    CHECK(ctx, EvaluateMaterialGraphOpacity(values(nearly), 0.f).repeats);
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
    bool Initialize(bool linear = false)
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
        sampler.Filter = linear ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT;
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

    void SetTime(float time)
    {
        std::vector<float> frame(16384u, 0.f);
        frame[4u * 16u + 3u * 4u] = time;
        m_context->UpdateSubresource(m_perFrame.Get(), 0u, nullptr, frame.data(), 0u, 0u);
    }

    ComPtr<ID3D11ShaderResourceView> Texture8(const std::vector<uint8_t>& rgba, uint32_t size, bool srgb)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = desc.Height = size;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1u;
        desc.Format = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA data{rgba.data(), size * 4u, 0u};
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> view;
        if (SUCCEEDED(m_device->CreateTexture2D(&desc, &data, &texture)))
            (void)m_device->CreateShaderResourceView(texture.Get(), nullptr, &view);
        return view;
    }

    // The textures of a graph in their slots (t13, t9, t16, t17).
    void BindGraphTextures(const std::array<ID3D11ShaderResourceView*, assets::kMaterialGraphMaxTextures>& views)
    {
        constexpr UINT slots[] = {13u, 9u, 16u, 17u};
        for (size_t i = 0u; i < views.size(); ++i)
            m_context->PSSetShaderResources(slots[i], 1u, &views[i]);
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
        Program& program = m_programs[std::string(file) + "|" + std::to_string(static_cast<uint64_t>(flags)) + "|" + varyings + fill];
        if (!program.pixel && !Compile(file, flags, varyings, fill, program))
            return false;
        const ComPtr<ID3D11Buffer> material = Buffer(perMaterial.data(), static_cast<uint32_t>(perMaterial.size()));
        if (!material)
            return false;
        ID3D11Buffer* buffers[] = {m_perFrame.Get(), nullptr, material.Get()};
        m_context->PSSetConstantBuffers(0u, 3u, buffers);
        m_context->PSSetSamplers(0u, 1u, m_sampler.GetAddressOf());
        m_context->PSSetShaderResources(0u, 1u, &albedo);
        if (graphTexture)
            m_context->PSSetShaderResources(13u, 1u, &graphTexture);
        m_context->VSSetShader(program.vertex.Get(), nullptr, 0u);
        m_context->PSSetShader(program.pixel.Get(), nullptr, 0u);
        return Run(out);
    }

private:
    struct Program
    {
        ComPtr<ID3D11VertexShader> vertex;
        ComPtr<ID3D11PixelShader> pixel;
    };

    bool Compile(const char* file, ShaderVariantFlag flags, const std::string& varyings, const std::string& fill, Program& out)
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
        return SUCCEEDED(m_device->CreateVertexShader(vsCode.bytecode.data(), vsCode.bytecode.size(), nullptr, &out.vertex)) &&
               SUCCEEDED(m_device->CreatePixelShader(psCode.bytecode.data(), psCode.bytecode.size(), nullptr, &out.pixel));
    }

    bool Run(std::vector<bool>& out)
    {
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
    std::map<std::string, Program> m_programs;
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

// Rays and shadow map cut the same holes: many random graphs through the shadow
// shaders on WARP, against what the traversal tests with.
void TestRaysCutLikeTheShadowMap(test::TestContext& ctx)
{
    namespace sb = engine::renderer::addons::scene_bvh;
    using Source = MaterialGraphOpacity::Source;
    CoverageRenderer renderer;
    const bool ready = renderer.Initialize(true);
    CHECK(ctx, ready);
    if (!ready)
        return;

    assets::AssetRegistry registry;
    struct Image { TextureHandle handle; ComPtr<ID3D11ShaderResourceView> view; };
    std::map<std::string, Image> images;
    constexpr uint32_t kSize = 8u;
    uint32_t nextHandle = 900u;
    // Smooth, so that the resolution of a layer does not decide.
    const auto addImage = [&](const char* name, bool srgb, float phase) {
        std::vector<uint8_t> rgba;
        for (uint32_t y = 0u; y < kSize; ++y)
            for (uint32_t x = 0u; x < kSize; ++x)
            {
                const float u = (float(x) + 0.5f) / kSize * 6.2831853f, v = (float(y) + 0.5f) / kSize * 6.2831853f;
                const auto wave = [&](float a, float b, float p) {
                    return static_cast<uint8_t>(127.5f + 127.f * std::sin(a * u + b * v + p + phase));
                };
                rgba.insert(rgba.end(), {wave(1.f, 0.f, 0.3f), wave(0.f, 1.f, 1.f), wave(1.f, 1.f, 2.f), wave(1.f, -1.f, 0.f)});
            }
        auto asset = std::make_unique<assets::TextureAsset>();
        asset->state = assets::AssetState::Loaded;
        asset->width = asset->height = kSize;
        asset->format = assets::TextureFormat::RGBA8_UNORM;
        asset->pixelData = rgba;
        const TextureHandle handle = TextureHandle::Make(nextHandle++, 1u);
        registry.SetGpuTextureAsset(handle, registry.textures.Add(std::move(asset)), srgb);
        images[name] = {handle, renderer.Texture8(rgba, kSize, srgb)};
    };
    addImage("albedo", true, 0.4f);   // not at the cutoff in a corner
    addImage("leaf", true, 0.9f);
    addImage("mask", false, 2.1f);
    for (const uint32_t size : {8u, 1024u})
    {
        auto asset = std::make_unique<assets::TextureAsset>();
        asset->state = assets::AssetState::Loaded;
        asset->format = assets::TextureFormat::RGBA8_UNORM;
        asset->width = asset->height = size;
        asset->pixelData.resize(size * size * 4u, 255u);
        for (uint32_t i = 0u; i < size * size; ++i)
            asset->pixelData[i * 4u + 3u] = (size == 8u ? i % 8u >= 4u : i % 2u == 0u) ? 255u : 0u;
        const TextureHandle handle = TextureHandle::Make(nextHandle++, 1u);
        images[size == 8u ? "binary" : "stripes"] = {handle, renderer.Texture8(asset->pixelData, size, false)};
        registry.SetGpuTextureAsset(handle, registry.textures.Add(std::move(asset)));
    }
    const auto addShader = [&](const char* path) {
        auto asset = std::make_unique<assets::ShaderAsset>();
        asset->debugName = path;
        return registry.GetOrAddShader(path, std::move(asset));
    };
    const ShaderHandle pbrShadow = addShader("shaders/shadow_pbr.ps.hlsl");
    const ShaderHandle litShadow = addShader("shaders/shadow.ps.hlsl");

    MaterialSystem materials;
    enum class Path { Lit, Pbr, Unlit, Box };
    const ShaderHandle unlitShadow = addShader("shaders/quad_unlit.ps.hlsl");
    const auto addMaterial = [&](const Graph& graph, Path path, bool albedo) {
        const auto compiled = assets::CompileMaterialGraph(graph);
        GraphTextures textures{};
        for (size_t i = 0u; i < textures.size(); ++i)
            if (!compiled.textures[i].empty())
                textures[i] = images.at(compiled.textures[i]).handle;
        MaterialHandle material;
        if (path == Path::Pbr || path == Path::Box)
        {
            pbr::PbrMasterMaterial::Config config{};
            config.materialGraph = true;
            config.shadowFs = pbrShadow;
            material = pbr::PbrMasterMaterial::Create(materials, config).CreateInstance("RayPbr").AlphaTest(0.5f).Build();
            materials.SetVec2(material, "uvScale", {2.f, 1.f});
            materials.SetVec2(material, "uvOffset", {0.f, 0.25f});
            if (path == Path::Box)
                materials.SetFloat(material, "boxTileSize", 2.f);
            MaterialRuntimeBridge::SetRuntimeDesc(materials, material, *MaterialRuntimeBridge::GetRuntimeDesc(
                materials, materials.GetInstance(material)->materialDefinition));
        }
        else if (path == Path::Unlit)
        {
            unlit::UnlitMaterialCreateInfo info{};
            info.name = "RayUnlit";
            info.alphaTest = true;
            info.alphaCutoff = 0.5f;
            info.enableBaseColorMap = albedo;
            info.shadowFragmentShader = unlitShadow;
            info.materialGraph = true;
            material = unlit::UnlitMaterial::Register(materials, info);
        }
        else
        {
            lit::LitMaterialCreateInfo info{};
            info.name = "RayLit";
            info.alphaTest = true;
            info.shadowFragmentShader = litShadow;
            info.materialGraph = true;
            material = lit::LitMaterial::Register(materials, info);
        }
        if (albedo)
            materials.SetTexture(material, "albedo", images.at("albedo").handle);
        SetMaterialGraph(materials, material, compiled, textures);
        std::array<ID3D11ShaderResourceView*, assets::kMaterialGraphMaxTextures> views{};
        for (size_t i = 0u; i < views.size(); ++i)
            views[i] = textures[i].IsValid() ? images.at(compiled.textures[i]).view.Get() : nullptr;
        renderer.BindGraphTextures(views);
        return material;
    };

    sb::AlphaMaterials alpha;
    uint64_t frame = 0u;
    uint32_t byTexture = 0u, byBake = 0u, animated = 0u, judged = 0u, unsure = 0u;
    // Pixels where the two differ, and not just by a hair; SIZE_MAX: rays do not see this graph.
    const auto compare = [&](const Graph& graph, Path path, bool albedo, float time, bool strict = false, float cutoff = 0.5f) {
        const bool pbr = path == Path::Pbr || path == Path::Box;
        const MaterialHandle material = addMaterial(graph, path, albedo);
        materials.SetFloat(material, "alphaCutoff", cutoff);
        frame += sb::AlphaMaterials::kKeepFrames + 1u;   // frees the layers of the graphs before
        alpha.BeginUpdate(&materials, &registry, frame, time - 0.5f);
        const uint32_t before = alpha.GetStats().unsupported;
        (void)alpha.Resolve(material);
        if (alpha.GetStats().unsupported != before)
            return SIZE_MAX;
        alpha.BeginUpdate(&materials, &registry, ++frame, time);   // animated values move on
        const collision::SceneBvhAlpha a = alpha.Resolve(material);
        MaterialGraphValues values = ReadMaterialGraphValues(*materials.GetInstance(material));
        const Source source = EvaluateMaterialGraphOpacity(values, time).source;
        byTexture += source == Source::Texture ? 1u : 0u;
        byBake += source == Source::Baked ? 1u : 0u;
        animated += a.animation != 0u ? 1u : 0u;

        renderer.SetTime(time);
        const bool graphVariant = GetMaterialGraphCutout(materials, material).active;
        const std::string mesh = a.unitUv || strict ? "c" : "(c * 1.7 - 0.3)";
        std::vector<bool> raster;
        const bool drawn = renderer.Draw(pbr ? "shadow_pbr.ps.hlsl" : path == Path::Unlit ? "quad_unlit.ps.hlsl" : "shadow.ps.hlsl",
            ShaderVariantFlag::AlphaTest | ShaderVariantFlag::ShadowPass |
                (graphVariant ? ShaderVariantFlag::MaterialGraph : ShaderVariantFlag::None),
            pbr ? "float2 uv : TEXCOORD0; float3 l : TEXCOORD1; float2 m : TEXCOORD2; float3 w : TEXCOORD3;"
                : path == Path::Unlit ? "float3 w : TEXCOORD1; float3 n : TEXCOORD2; float2 uv : TEXCOORD0;"
                                      : "float2 uv : TEXCOORD0; float3 w : TEXCOORD1;",
            pbr ? "o.m = " + mesh + "; o.uv = o.m * float2(2, 1) + float2(0, 0.25); o.l = float3(o.m * 2, 0);"
                : "o.uv = " + mesh + ";",
            materials.GetCBData(material), albedo ? images.at("albedo").view.Get() : nullptr, nullptr, raster);
        CHECK(ctx, drawn);
        if (!drawn)
            return size_t{0};
        const collision::BvhAlphaContext layers = alpha.CpuLayers();
        const auto ray = [&](float u, float v, float margin) {
            collision::GpuBvhInstance g{};
            g.flags = (static_cast<uint32_t>(a.mode) << collision::kSceneBvhAlphaModeShift) |
                      (a.layer << collision::kSceneBvhAlphaLayerShift);
            g.alphaThreshold = a.threshold + margin;
            g.alphaUvScale[0] = a.uvScale[0];
            g.alphaUvScale[1] = a.uvScale[1];
            g.alphaUvOffsetU = a.uvOffset[0];
            g.alphaUvOffsetV = a.uvOffset[1];
            collision::BvhTriangleUv uv{};
            for (float* corner : {uv.uv0, uv.uv1, uv.uv2})
            {
                corner[0] = u;
                corner[1] = v;
            }
            collision::BvhAlphaContext context = layers;
            context.uvs = &uv;
            collision::BvhTriangle triangle{};
            triangle.v1[0] = triangle.v2[1] = 1.f;
            if (a.mode == collision::SceneBvhAlphaMode::BoxUv)
                g.alphaUvScale[0] = g.alphaUvScale[1] = g.alphaUvOffsetU = 1.f / a.boxTileSize;
            return collision::BvhAlphaHit(g, triangle, 0u, {2.f * u, 2.f * v, 0.f}, 0.f, 0.f, context);
        };
        size_t different = 0u;
        for (uint32_t y = 0u; y < kTargetSize; ++y)
            for (uint32_t x = 0u; x < kTargetSize; ++x)
            {
                float u = (float(x) + 0.5f) / kTargetSize, v = 1.f - (float(y) + 0.5f) / kTargetSize;
                if (!a.unitUv && !strict)
                {
                    u = u * 1.7f - 0.3f;
                    v = v * 1.7f - 0.3f;
                }
                const bool hit = ray(u, v, 0.f);
                bool clear = ray(u, v, 0.03f) == hit && ray(u, v, -0.03f) == hit;
                for (const float d : {-1.f / 256.f, 1.f / 256.f})
                    clear = clear && ray(u + d, v, 0.f) == hit && ray(u, v + d, 0.f) == hit;
                if (a.unitUv && (u < 0.01f || v < 0.01f || u > 0.99f || v > 0.99f))
                    clear = false;   // the layer wraps there, the graph does not
                if (!strict && !clear)
                {
                    ++unsure;
                    continue;
                }
                ++judged;
                different += raster[size_t(y) * kTargetSize + x] != hit ? 1u : 0u;
            }
        return different;
    };

    // The materials of the CutTest project: tiled, linked, scrolling.
    Graph tiled = MakeGraph({{1, Node::Texture, 0, 0, {}, {}, "leaf"}}, 1u);
    tiled.nodes[0].uvScale = {2.f, 2.f};
    Graph linked = MakeGraph({{1, Node::Vector2, 0, 0, {2.f, 3.f, 0.f}}}, 0u);
    linked.uvScaleLink = 1u;
    Graph scroll = tiled;
    scroll.nodes[0].uvScroll = {0.13f, -0.07f};
    for (const Path path : {Path::Lit, Path::Pbr})
    {
        CHECK_EQ(ctx, compare(tiled, path, true, 1.f), size_t(0));
        CHECK_EQ(ctx, compare(linked, path, true, 1.f), size_t(0));
        for (const float time : {1.f, 7.3f, 4000.5f})
            CHECK_EQ(ctx, compare(scroll, path, true, time), size_t(0));
    }
    CHECK_EQ(ctx, byBake, 0u);
    CHECK_EQ(ctx, animated, 6u);
    CHECK_EQ(ctx, compare(tiled, Path::Box, true, 1.f), size_t(0));
    CHECK_EQ(ctx, compare(linked, Path::Box, true, 1.f), size_t(0));
    CHECK_EQ(ctx, compare(scroll, Path::Unlit, false, 1.f), size_t(0));
    // No threshold margin here: all fully white texels must survive cutoff 1.
    Graph faint = MakeGraph({{1, Node::Texture, 0, 0, {}, {}, "binary"}, {2, Node::Color},
                             {3, Node::Mix, 1, 2, {1.f, 1.f, 0.99f}}, {4, Node::Mix, 3, 2, {1.f, 1.f, 0.99f}}}, 4u);
    CHECK_EQ(ctx, compare(faint, Path::Lit, false, 1.f, true, 1.f), size_t(0));
    faint.nodes[0].uvScroll = {0.125f, 0.f};
    CHECK_EQ(ctx, compare(faint, Path::Lit, false, 1.f, true, 1.f), size_t(0));
    Graph fixed = MakeGraph({{1, Node::Texture, 0, 0, {}, {}, "stripes"}, {2, Node::Multiply, 1, 1}}, 2u);
    fixed.nodes[0].uvScale = {0.f, 0.f};
    fixed.nodes[0].uvOffset = {0.5f / 1024.f, 0.5f / 1024.f};
    CHECK_EQ(ctx, compare(fixed, Path::Lit, false, 0.f, true), size_t(0));
    // Uniform within 0..1, but not outside: the albedo at uv * uv * 0.1.
    Graph bent = MakeGraph({{1, Node::UV, 0, 0, {0.1f, 0.1f, 0.f}}}, 0u);
    bent.uvScaleLink = 1u;
    const MaterialHandle bentMaterial = addMaterial(bent, Path::Lit, true);
    alpha.BeginUpdate(&materials, &registry, ++frame, 0.f);
    const collision::SceneBvhAlpha bentAlpha = alpha.Resolve(bentMaterial);
    CHECK(ctx, bentAlpha.mode == collision::SceneBvhAlphaMode::MeshUv && bentAlpha.unitUv);

    const char* seed = std::getenv("KROM_CUTOUT_SEED");   // other graphs than in every run
    std::mt19937 rng(seed ? static_cast<uint32_t>(std::atoi(seed)) : 4711u);
    const auto pick = [&](std::initializer_list<float> list) {
        return *(list.begin() + std::uniform_int_distribution<size_t>(0u, list.size() - 1u)(rng));
    };
    uint32_t wrongGraphs = 0u, closed = 0u, tested = 0u;
    for (uint32_t round = 0u; round < 1500u; ++round)
    {
        Graph graph;
        const uint32_t count = std::uniform_int_distribution<uint32_t>(1u, 8u)(rng);
        constexpr Node kinds[] = {Node::Texture, Node::Texture, Node::Texture, Node::UV, Node::Value, Node::Color, Node::Vector2,
                                  Node::Add, Node::Multiply, Node::Mix, Node::Mix, Node::Separate, Node::Subtract, Node::Power,
                                  Node::Invert, Node::Clamp, Node::Remap, Node::Sine, Node::Time};
        for (uint32_t id = 1u; id <= count; ++id)
        {
            assets::MaterialGraphNode node{};
            node.id = id;
            node.type = kinds[std::uniform_int_distribution<size_t>(0u, std::size(kinds) - 1u)(rng)];
            if (id == count && id > 2u && round % 4u == 0u)   // more graphs of several textures
                node.type = rng() % 2u ? Node::Mix : Node::Multiply;
            const auto link = [&] { return std::uniform_int_distribution<uint32_t>(id > 2u ? 1u : 0u, id - 1u)(rng); };
            node.value = {pick({0.5f, 1.f, 2.f, -1.f}), pick({0.25f, 1.f, 3.f}), pick({0.f, 0.3f, 0.5f, 1.f})};
            const int inputs = assets::MaterialNodeInputCount(node.type);
            if (node.type == Node::Separate)
                node.value.x = pick({0.f, 1.f, 2.f, 3.f});
            if (node.type == Node::Texture)
            {
                node.texturePath = rng() % 2u ? "leaf" : "mask";
                node.uvScale = {pick({1.f, 2.f, 0.5f, -1.f}), pick({1.f, 3.f, 1.5f})};
                node.uvOffset = {pick({0.f, 0.f, 0.3f}), pick({0.f, -0.2f})};
                if (rng() % 5u == 0u)
                    node.uvScroll = {0.11f, 0.f};
                node.a = rng() % 2u ? link() : 0u;
                if (rng() % 6u == 0u)
                    node.uvScaleLink = link();
                if (rng() % 6u == 0u)
                    node.uvOffsetLink = link();
            }
            else
            {
                node.a = inputs > 0 ? link() : 0u;
                node.b = inputs > 1 && node.type != Node::Power ? link() : 0u;   // pow(0, 0) is up to the GPU
                node.c = inputs > 2 && rng() % 2u ? link() : 0u;
            }
            graph.nodes.push_back(node);
        }
        if (rng() % 6u == 0u)
            (rng() % 2u ? graph.uvScaleLink : graph.uvOffsetLink) = count;
        else
            graph.baseColor = count;
        if (!assets::CompileMaterialGraph(graph).Active())
            continue;
        ++tested;
        const float time = pick({0.f, 0.4f, 3.7f});
        const Path path = rng() % 2u != 0u ? Path::Pbr : Path::Lit;
        const size_t different = compare(graph, path, true, time);
        if (round % 4u == 0u)
        {
            const Path extra = round % 8u == 0u ? Path::Unlit : Path::Box;
            const size_t delta = compare(graph, extra, true, time);
            if (delta != SIZE_MAX && delta > 5u)
            {
                ++wrongGraphs;
                std::fprintf(stderr, "Rays against shadow map, %s graph %u: %zu pixels differ\n",
                             extra == Path::Unlit ? "unlit" : "box", round, delta);
            }
        }
        if (different == SIZE_MAX)
        {
            ++closed;
            continue;
        }
        if (different > 5u)   // half a percent
        {
            ++wrongGraphs;
            if (wrongGraphs <= 5u)
            {
                std::fprintf(stderr, "Rays against shadow map, graph %u: %zu pixels differ\n", round, different);
                for (const auto& n : graph.nodes)
                    std::fprintf(stderr, "  %u type %d in %u %u %u value %g %g %g scale %g %g offset %g %g scroll %g links %u %u\n", n.id,
                                 int(n.type), n.a, n.b, n.c, n.value.x, n.value.y, n.value.z, n.uvScale.x, n.uvScale.y,
                                 n.uvOffset.x, n.uvOffset.y, n.uvScroll.x, n.uvScaleLink, n.uvOffsetLink);
            }
        }
    }
    CHECK_EQ(ctx, wrongGraphs, 0u);
    // The comparison is worth something: all ways were taken, most pixels judged.
    CHECK(ctx, byTexture > 100u && byBake > 30u && animated > 20u);
    CHECK(ctx, judged > unsure * 3u);
    std::fprintf(stderr, "Rays against shadow map: %u graphs, %u by texture, %u baked, %u animated, %u closed, %u of %u pixels judged\n",
                 tested, byTexture, byBake, animated, closed, judged, judged + unsure);
}
#endif

} // namespace

int RunAlphaCutoutTests()
{
    test::TestSuite suite("AlphaCutout");
    suite.Add("Graphs that shape the cutout", TestGraphCutoutAnalysis)
        .Add("Graph opacity for rays", TestGraphOpacityAnalysis)
        .Add("Shadow pass keeps the graph where it cuts", TestShadowPassKeepsGraphCutout)
        .Add("Animated cutouts are not cached", TestAnimatedCutoutIsNotCached)
        .Add("Shadow cutout shaders compile", TestShadowCutoutShadersCompile);
#if defined(_WIN32) && defined(KROM_DX11_BACKEND)
    suite.Add("Image and shadow cut the same pixels", TestImageAndShadowCutTheSamePixels)
        .Add("Rays and shadow map cut the same pixels", TestRaysCutLikeTheShadowMap);
#endif
    return suite.Run();
}
