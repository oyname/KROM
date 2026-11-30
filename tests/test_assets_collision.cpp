#include "TestFramework.hpp"
#include "core/PathUtf8.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "assets/AssetPipeline.hpp"
#include "assets/KMeshSerializer.hpp"
#include "assets/KMeshFormat.hpp"
#include "assets/VertexLayoutBridge.hpp"
#include "platform/StdFilesystem.hpp"
#include "jobs/JobSystem.hpp"
#include "renderer/ShaderCompiler.hpp"
#include "addons/mesh_renderer/MeshAssetSceneBindings.hpp"
#include "collision/SceneQueries.hpp"
#include "addons/mesh_renderer/MeshSceneQueries.hpp"
#include "GltfImporter.hpp"
#include "NullDevice.hpp"
#include "scene/Scene.hpp"
#include "scene/BoundsSystem.hpp"
#include "scene/TransformSystem.hpp"
#include "addons/mesh_renderer/MeshBounds.hpp"
#include "ecs/Components.hpp"
#include <filesystem>
#include <fstream>
#include <future>
#include <string>
#include <thread>
#include <vector>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstddef>

using namespace engine;
using namespace engine::assets;
using namespace engine::collision;
using namespace engine::addons::gltf;

namespace {

[[nodiscard]] ecs::ComponentMetaRegistry CreateAssetCollisionRegistry()
{
    ecs::ComponentMetaRegistry registry;
    RegisterCoreComponents(registry);
    RegisterMeshRendererComponents(registry);
    return registry;
}

[[nodiscard]] const renderer::VertexAttribute* FindAttribute(
    const renderer::VertexLayout& layout,
    renderer::VertexSemantic     semantic) noexcept
{
    for (const auto& attr : layout.attributes)
    {
        if (attr.semantic == semantic)
            return &attr;
    }
    return nullptr;
}

} // namespace

static void TestAssetPipelineLoadAndReload(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "krom_asset_pipeline_test";
    fs::create_directories(root);


    {
        std::ofstream(root / "tri.mesh") << "v 0 0 0\nv 1 0 0\nv 0 1 0\ni 0 1 2\n";
        std::ofstream(root / "tex.tex") << "1 1\n255 0 0 255\n";
        std::ofstream(root / "test.vert") << "void main(){}\n";
        std::ofstream(root / "test.frag") << "void main(){}\n";
        std::ofstream(root / "mat.mat") << "vertex test.vert\nfragment test.frag\nvec4 tint 1 0 0 1\ntexture albedo tex.tex\n";
    }

    AssetRegistry registry;
    renderer::null_backend::NullDevice device;
    renderer::IDevice::DeviceDesc dd{}; dd.appName = "asset-test";
    CHECK(ctx, device.Initialize(dd));

    AssetPipeline pipeline(registry, &device);
    mesh_renderer::ConfigureAssetPipeline(pipeline);
    pipeline.SetAssetRoot(root);

    auto meshH = pipeline.LoadMesh("tri.mesh");
    auto texH = pipeline.LoadTexture("tex.tex");
    const auto normalH = pipeline.LoadTexture("tex.tex", TextureLoadRole::NormalMap);
    const auto dataH = pipeline.LoadTexture("tex.tex", TextureLoadRole::LinearData);
    auto vsH = pipeline.LoadShader("test.vert", ShaderStage::Vertex);
    auto matH = pipeline.LoadMaterial("mat.mat");
    pipeline.UploadPendingGpuAssets();

    CHECK_VALID(ctx, meshH);
    CHECK_VALID(ctx, texH);
    CHECK_VALID(ctx, normalH);
    CHECK_VALID(ctx, dataH);
    CHECK(ctx, normalH != texH && normalH != dataH && texH != dataH);
    CHECK_EQ(ctx, registry.textures.Get(normalH)->path, std::string("tex.tex"));
    CHECK_EQ(ctx, registry.textures.Get(normalH)->metadata.normalEncoding, NormalEncoding::RGB);
    CHECK_EQ(ctx, registry.textures.Get(normalH)->metadata.colorSpace, ColorSpace::Linear);
    CHECK_EQ(ctx, registry.textures.Get(dataH)->metadata.semantic, TextureSemantic::Data);
    CHECK_EQ(ctx, registry.textures.Get(texH)->metadata.normalEncoding, NormalEncoding::None);
    CHECK_EQ(ctx, pipeline.LoadTexture("tex.tex", TextureLoadRole::NormalMap), normalH);
    CHECK_VALID(ctx, vsH);
    CHECK_VALID(ctx, matH);
    CHECK_EQ(ctx, registry.meshes.Get(meshH)->state, AssetState::Loaded);
    CHECK_EQ(ctx, registry.textures.Get(texH)->state, AssetState::Loaded);
    CHECK_EQ(ctx, registry.shaders.Get(vsH)->state, AssetState::Loaded);
    CHECK_EQ(ctx, registry.materials.Get(matH)->state, AssetState::Loaded);
    CHECK(ctx, registry.textures.Get(texH)->gpuStatus.uploaded);
    CHECK(ctx, pipeline.GetGpuTexture(texH).IsValid());
    CHECK(ctx, pipeline.GetGpuShader(vsH).IsValid());
    CHECK_GT(ctx, registry.shaders.Get(vsH)->compiledArtifacts.size(), 0u);

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    { std::ofstream(root / "tri.mesh") << "v 0 0 0\nv 2 0 0\nv 0 2 0\ni 0 1 2\n"; }
    { std::ofstream(root / "tex.tex") << "1 1\n128 128 255 255\n"; }
    pipeline.PollHotReload();
    CHECK_EQ(ctx, registry.textures.Get(normalH)->metadata.normalEncoding, NormalEncoding::RGB);
    CHECK_EQ(ctx, registry.textures.Get(normalH)->pixelData[0], uint8_t(128));

    auto* mesh = registry.meshes.Get(meshH);
    CHECK_EQ(ctx, mesh->submeshes[0].positions[3], 2.f);

    device.Shutdown();
    fs::remove_all(root);
}

// Shader caches are built through the worker pool of the engine. Per shader the
// result (artifact, asset state) has to be what the former implementation
// produced, which started one std::async per pending shader.
static void TestShaderCachesBuildThroughPool(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "krom_shader_cache_pool_test";
    std::error_code ec;
    fs::remove_all(root, ec);

    constexpr size_t kShaderCount = 26u;
    const auto isBroken = [](size_t i) { return i == 5u || i == 17u; };

    const auto fill = [&](AssetRegistry& registry, std::vector<ShaderHandle>& handles) {
        for (size_t i = 0; i < kShaderCount; ++i)
        {
            auto shader = std::make_unique<ShaderAsset>();
            shader->debugName = "PoolShader" + std::to_string(i);
            shader->path = "pool_shader_" + std::to_string(i);
            shader->stage = (i % 2u) ? ShaderStage::Fragment : ShaderStage::Vertex;
            shader->entryPoint = "main";
            shader->state = AssetState::Loaded;
            if (!isBroken(i))   // a broken shader has neither source nor bytecode
                shader->sourceCode = "// shader " + std::to_string(i) + "\nvoid main() { float v = "
                    + std::to_string(i) + ".0; }\n";
            handles.push_back(registry.shaders.Add(std::move(shader)));
        }
    };

    // Everything the build leaves behind, per shader, as text.
    const auto describe = [](AssetRegistry& registry, const std::vector<ShaderHandle>& handles) {
        std::vector<std::string> out;
        for (const ShaderHandle h : handles)
        {
            const ShaderAsset* shader = registry.shaders.Get(h);
            std::string text = "state=" + std::to_string(static_cast<int>(shader->state))
                + " artifacts=" + std::to_string(shader->compiledArtifacts.size());
            for (const CompiledShaderArtifact& a : shader->compiledArtifacts)
            {
                text += " | target=" + std::to_string(static_cast<int>(a.target))
                    + " stage=" + std::to_string(static_cast<int>(a.stage))
                    + " entry=" + a.entryPoint + " name=" + a.debugName
                    + " bytes=" + std::string(a.bytecode.begin(), a.bytecode.end())
                    + " source=" + a.sourceText
                    + " hash=" + std::to_string(a.sourceHash)
                    + " key=" + a.cacheKey
                    + " schema=" + std::to_string(a.cacheSchemaVersion)
                    + " deps=" + std::to_string(a.dependencies.size())
                    + " contract=" + std::to_string(a.contract.contractHash)
                    + " state=" + std::to_string(a.contract.pipelineStateKey);
                for (const std::string& define : a.defines)
                    text += " define=" + define;
            }
            out.push_back(std::move(text));
        }
        return out;
    };

    enum class Mode { Pool, NoPool, FormerAsync };
    uint32_t peakWorkers = 0u;
    const auto build = [&](Mode mode, const char* cacheName) {
        // Own empty cache directory: every variant really compiles.
        renderer::ShaderCompiler::SetCacheDirectory(root / cacheName);
        AssetRegistry registry;
        std::vector<ShaderHandle> handles;
        fill(registry, handles);
        renderer::null_backend::NullDevice device;
        renderer::IDevice::DeviceDesc dd{}; dd.appName = "shader-cache-pool-test";
        CHECK(ctx, device.Initialize(dd));
        AssetPipeline pipeline(registry, &device);
        const ShaderTargetProfile target = renderer::ShaderCompiler::ResolveTargetProfile(device);

        if (mode == Mode::Pool)
        {
            jobs::JobSystem pool;
            pool.Initialize(4u);
            pipeline.SetJobSystem(&pool);
            pool.ResetPeakActiveWorkers();
            pipeline.BuildPendingShaderCaches();
            peakWorkers = pool.PeakActiveWorkers();
            pipeline.SetJobSystem(nullptr);
            pool.Shutdown();
        }
        else if (mode == Mode::NoPool)
        {
            pipeline.BuildPendingShaderCaches();
        }
        else
        {
            // The implementation before the change, kept here as the reference.
            std::vector<std::future<void>> futures;
            for (const ShaderHandle h : handles)
                futures.push_back(std::async(std::launch::async,
                    [&pipeline, h, target]() { (void)pipeline.BuildShaderCache(h, target); }));
            for (auto& f : futures)
                f.get();
        }

        std::vector<std::string> result = describe(registry, handles);

        // A second run changes nothing: broken shaders are not retried, the others
        // replace their artifact in place.
        pipeline.BuildPendingShaderCaches();
        CHECK(ctx, describe(registry, handles) == result);
        device.Shutdown();
        return result;
    };

    const std::vector<std::string> viaPool   = build(Mode::Pool, "pool");
    const std::vector<std::string> noPool    = build(Mode::NoPool, "nopool");
    const std::vector<std::string> reference = build(Mode::FormerAsync, "async");
    renderer::ShaderCompiler::SetCacheDirectory({});

    CHECK_GT(ctx, peakWorkers, 0u);                 // the pool did the work
    CHECK_EQ(ctx, viaPool.size(), kShaderCount);
    CHECK_EQ(ctx, reference.size(), kShaderCount);
    size_t differsFromReference = 0u;
    size_t differsFromNoPool = 0u;
    size_t wrongState = 0u;
    for (size_t i = 0; i < kShaderCount && i < viaPool.size() && i < reference.size() && i < noPool.size(); ++i)
    {
        if (viaPool[i] != reference[i]) ++differsFromReference;
        if (viaPool[i] != noPool[i])    ++differsFromNoPool;
        // Error handling per shader: a broken one fails alone, all others are built.
        const std::string expected = isBroken(i)
            ? "state=" + std::to_string(static_cast<int>(AssetState::Failed)) + " artifacts=0"
            : "state=" + std::to_string(static_cast<int>(AssetState::Loaded)) + " artifacts=1 |";
        if (viaPool[i].rfind(expected, 0) != 0u) ++wrongState;
    }
    CHECK_EQ(ctx, differsFromReference, size_t(0));
    CHECK_EQ(ctx, differsFromNoPool, size_t(0));
    CHECK_EQ(ctx, wrongState, size_t(0));

    fs::remove_all(root, ec);
}

// Pfade sind in der Engine UTF-8; auf der Platte muss der echte Name landen
// (kein "GroÃŸe" durch ANSI-Interpretation), und Altbestand mit ANSI-Bytes
// darf beim Laden nicht werfen.
static void TestUtf8PathsRoundTripToDisk(test::TestContext& ctx)
{
    namespace fs = std::filesystem;

    const std::string relative = "Materials/Mask/GroßeZähne.mat";
    CHECK(ctx, PathFromUtf8(relative) == fs::path(u8"Materials/Mask/GroßeZähne.mat"));
    CHECK(ctx, PathToGenericUtf8(PathFromUtf8(relative)) == relative);
    CHECK(ctx, PathToUtf8(fs::path(u8"Würfel.glb")) == std::string("Würfel.glb"));
    CHECK(ctx, !PathFromUtf8("einheitsw\xFC" "rfel.glb").empty());

    const fs::path root = fs::temp_directory_path() / u8"krom_utf8_path_test_äöü";
    fs::remove_all(root);

    platform::StdFilesystem filesystem;
    const std::string rootUtf8 = PathToUtf8(root);
    CHECK(ctx, filesystem.CreateDirectories((rootUtf8 + "/Modelle").c_str()));
    CHECK(ctx, filesystem.WriteText((rootUtf8 + "/Modelle/Würfel.mesh").c_str(),
                                    "v 0 0 0\nv 1 0 0\nv 0 1 0\ni 0 1 2\n"));
    CHECK(ctx, fs::exists(root / u8"Modelle" / u8"Würfel.mesh"));
    CHECK(ctx, filesystem.FileExists((rootUtf8 + "/Modelle/Würfel.mesh").c_str()));

    std::vector<std::string> listed;
    filesystem.ListFiles((rootUtf8 + "/Modelle").c_str(), nullptr, listed);
    CHECK_EQ(ctx, listed.size(), 1u);
    if (!listed.empty())
        CHECK(ctx, PathFromUtf8(listed[0]).filename() == fs::path(u8"Würfel.mesh"));

    AssetRegistry registry;
    renderer::null_backend::NullDevice device;
    renderer::IDevice::DeviceDesc dd{}; dd.appName = "utf8-path-test";
    CHECK(ctx, device.Initialize(dd));
    {
        AssetPipeline pipeline(registry, &device);
        mesh_renderer::ConfigureAssetPipeline(pipeline);
        pipeline.SetAssetRoot(root);

        const MeshHandle mesh = pipeline.LoadMesh("Modelle/Würfel.mesh");
        CHECK_VALID(ctx, mesh);
        if (const MeshAsset* asset = registry.meshes.Get(mesh))
            CHECK_EQ(ctx, asset->state, AssetState::Loaded);
        CHECK(ctx, pipeline.ToAssetRelative(root / u8"Modelle" / u8"Würfel.mesh") ==
                   std::string("Modelle/Würfel.mesh"));
    }
    device.Shutdown();
    fs::remove_all(root);
}

static void TestKMeshRoundTrip(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "krom_kmesh_roundtrip_test";
    fs::create_directories(root);

    SubMeshData src;
    src.positions   = { 0.f,0.f,0.f, 1.f,0.f,0.f, 0.f,1.f,0.f };
    src.normals     = { 0.f,0.f,1.f, 0.f,0.f,1.f, 0.f,0.f,1.f };
    src.tangents    = { 1.f,0.f,0.f,1.f, 1.f,0.f,0.f,1.f, 1.f,0.f,0.f,1.f };
    src.uvs         = { 0.f,0.f, 1.f,0.f, 0.f,1.f };
    src.indices     = { 0u, 1u, 2u };
    src.materialIndex = 7u;

    const fs::path cache = root / "tri.kmesh";
    CHECK(ctx, KMeshSave(cache, { src }));

    std::vector<SubMeshData> loaded;
    CHECK(ctx, KMeshTryLoad(cache, loaded));
    CHECK_EQ(ctx, loaded.size(), 1u);
    if (!loaded.empty())
    {
        CHECK_EQ(ctx, loaded[0].materialIndex, 7u);
        CHECK_EQ(ctx, loaded[0].positions.size(), src.positions.size());
        CHECK_EQ(ctx, loaded[0].normals.size(), src.normals.size());
        CHECK_EQ(ctx, loaded[0].tangents.size(), src.tangents.size());
        CHECK_EQ(ctx, loaded[0].uvs.size(), src.uvs.size());
        CHECK_EQ(ctx, loaded[0].indices.size(), src.indices.size());
        CHECK(ctx, loaded[0].positions[3] == 1.f);
        CHECK(ctx, loaded[0].tangents[3] == 1.f);
        CHECK_EQ(ctx, loaded[0].indices[2], 2u);
    }

    fs::remove_all(root);
}

static void TestKMeshRawFastPathFillsInterleavedBytes(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "krom_kmesh_rawbytes_test";
    fs::create_directories(root);

    // pos(12) + normal(12) + uv(8) → canonical stride 32, 3 vertices
    SubMeshData src;
    src.positions = { 1.f, 2.f, 3.f,   4.f, 5.f, 6.f,   7.f, 8.f, 9.f };
    src.normals   = { 0.f, 0.f, 1.f,   0.f, 0.f, 1.f,   0.f, 0.f, 1.f };
    src.uvs       = { 0.1f, 0.2f,   0.3f, 0.4f,   0.5f, 0.6f };
    src.indices   = { 0u, 1u, 2u };

    const fs::path cache = root / "rawbytes.kmesh";
    CHECK(ctx, KMeshSave(cache, { src }));

    std::vector<SubMeshData> loaded;
    CHECK(ctx, KMeshTryLoad(cache, loaded));
    CHECK_EQ(ctx, loaded.size(), 1u);
    if (loaded.empty()) { fs::remove_all(root); return; }

    const SubMeshData& sm = loaded[0];
    const uint32_t expectedStride = 32u; // pos(12) + normal(12) + uv(8)
    const size_t   expectedBytes  = 3u * expectedStride;

    CHECK_EQ(ctx, sm.rawVertexStride, expectedStride);
    CHECK_EQ(ctx, sm.rawInterleavedBytes.size(), expectedBytes);

    if (sm.rawInterleavedBytes.size() == expectedBytes)
    {
        // Vertex 0: Position at byte 0, Normal at byte 12, UV at byte 24
        float pos0[3], nrm0[3], uv0[2];
        std::memcpy(pos0, sm.rawInterleavedBytes.data(),      12);
        std::memcpy(nrm0, sm.rawInterleavedBytes.data() + 12, 12);
        std::memcpy(uv0,  sm.rawInterleavedBytes.data() + 24,  8);

        CHECK(ctx, pos0[0] == 1.f && pos0[1] == 2.f && pos0[2] == 3.f);
        CHECK(ctx, nrm0[0] == 0.f && nrm0[1] == 0.f && nrm0[2] == 1.f);
        CHECK(ctx, uv0[0]  == 0.1f && uv0[1] == 0.2f);

        // Vertex 2 starts at byte offset 64 (2 * 32)
        float pos2[3];
        std::memcpy(pos2, sm.rawInterleavedBytes.data() + 64, 12);
        CHECK(ctx, pos2[0] == 7.f && pos2[1] == 8.f && pos2[2] == 9.f);
    }

    // Flat arrays must still be correct (unpack step ran over the block-read bytes)
    CHECK_EQ(ctx, sm.positions.size(), 9u);
    CHECK(ctx, sm.positions[3] == 4.f); // vertex 1 x
    CHECK(ctx, sm.uvs[2] == 0.3f);      // vertex 1 u

    fs::remove_all(root);
}

static void TestKMeshRejectsCorruptCounts(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "krom_kmesh_corrupt_test";
    fs::create_directories(root);

    SubMeshData src;
    src.positions = { 0.f,0.f,0.f, 1.f,0.f,0.f, 0.f,1.f,0.f };
    src.indices   = { 0u, 1u, 2u };

    const fs::path cache = root / "corrupt.kmesh";
    CHECK(ctx, KMeshSave(cache, { src }));

    // Nur Position → 1 Attribut; Submesh-Descriptor beginnt hinter Header + Attribut
    const std::streamoff descOffset =
        static_cast<std::streamoff>(sizeof(KMeshHeader) + sizeof(KMeshAttribute));

    auto patchUint32 = [&](std::streamoff offset, uint32_t value) {
        std::fstream f(cache, std::ios::binary | std::ios::in | std::ios::out);
        f.seekp(offset);
        f.write(reinterpret_cast<const char*>(&value), sizeof(value));
    };

    std::vector<SubMeshData> loaded;
    CHECK(ctx, KMeshTryLoad(cache, loaded));

    // vertexCount * 3 würde in 32 Bit überlaufen; Allokation wäre riesig
    patchUint32(descOffset + static_cast<std::streamoff>(offsetof(KMeshSubmeshDesc, vertexCount)),
                0x60000000u);
    CHECK(ctx, !KMeshTryLoad(cache, loaded));

    CHECK(ctx, KMeshSave(cache, { src }));
    patchUint32(descOffset + static_cast<std::streamoff>(offsetof(KMeshSubmeshDesc, indexCount)),
                0xFFFFFFF0u);
    CHECK(ctx, !KMeshTryLoad(cache, loaded));

    CHECK(ctx, KMeshSave(cache, { src }));
    patchUint32(static_cast<std::streamoff>(offsetof(KMeshHeader, submeshCount)), 0x7FFFFFFFu);
    CHECK(ctx, !KMeshTryLoad(cache, loaded));

    fs::remove_all(root);
}

static void TestVertexLayoutContractPreservesKMeshOffsets(test::TestContext& ctx)
{
    SubMeshData sm;
    sm.positions   = { 0.f, 0.f, 0.f };
    sm.normals     = { 0.f, 0.f, 1.f };
    sm.tangents    = { 1.f, 0.f, 0.f, 1.f };
    sm.uvs         = { 0.f, 0.f };
    sm.boneWeights = { 1.f, 0.f, 0.f, 0.f };
    sm.boneIndices = { 0u, 0u, 0u, 0u };

    std::string error;
    const renderer::VertexLayout layout =
        ResolveVertexLayout(renderer::VertexContracts::Shadow(), sm, &error);

    CHECK(ctx, error.empty());
    CHECK_EQ(ctx, layout.attributes.size(), 3u);
    CHECK_EQ(ctx, layout.bindings.size(), 1u);
    if (!layout.bindings.empty())
        CHECK_EQ(ctx, layout.bindings[0].stride, 80u);

    const renderer::VertexAttribute* position =
        FindAttribute(layout, renderer::VertexSemantic::Position);
    const renderer::VertexAttribute* boneWeight =
        FindAttribute(layout, renderer::VertexSemantic::BoneWeight);
    const renderer::VertexAttribute* boneIndex =
        FindAttribute(layout, renderer::VertexSemantic::BoneIndex);

    CHECK(ctx, position != nullptr);
    CHECK(ctx, boneWeight != nullptr);
    CHECK(ctx, boneIndex != nullptr);
    if (position)   CHECK_EQ(ctx, position->offset, 0u);
    if (boneWeight) CHECK_EQ(ctx, boneWeight->offset, 48u);
    if (boneIndex)  CHECK_EQ(ctx, boneIndex->offset, 64u);
}

static void TestVertexLayoutContractRejectsMissingRequiredSemantics(test::TestContext& ctx)
{
    SubMeshData sm;
    sm.positions = { 0.f, 0.f, 0.f };

    std::string error;
    const renderer::VertexLayout layout =
        ResolveVertexLayout(renderer::VertexContracts::StaticLit(), sm, &error);

    CHECK(ctx, layout.attributes.empty());
    CHECK(ctx, !error.empty());
}

static void TestSceneQueries(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry componentRegistry = CreateAssetCollisionRegistry();
    ecs::World world(componentRegistry);
    Scene scene(world);
    AssetRegistry registry;

    auto mesh = std::make_unique<MeshAsset>();
    mesh->state = AssetState::Loaded;
    SubMeshData sm;
    sm.positions = { 0.f,0.f,0.f, 1.f,0.f,0.f, 0.f,1.f,0.f };
    sm.indices = { 0,1,2 };
    mesh->submeshes.push_back(sm);
    MeshHandle mh = registry.GetOrAddMesh("inline.mesh", std::move(mesh));

    EntityID e = scene.CreateEntity("Tri");
    world.Add<MeshComponent>(e, mh);
    auto& b = world.Add<BoundsComponent>(e);
    b.centerLocal = { 0.5f,0.5f,0.f };
    b.extentsLocal = { 0.5f,0.5f,0.1f };
    scene.PropagateTransforms();
    BoundsSystem boundsSystem;
    mesh_renderer::UpdateLocalBoundsFromMeshes(world, registry);
    boundsSystem.Update(world);

    SceneQueries queries;
    queries.Build(world);

    RaycastHit hit{};
    CHECK(ctx, queries.Raycast({ {0.25f,0.25f,1.f},{0.f,0.f,-1.f} }, 10.f, hit));
    CHECK_EQ(ctx, hit.entity, e);
    CHECK(ctx, hit.distance >= 0.9f && hit.distance <= 1.1f);

    RaycastHit preciseHit{};
    CHECK(ctx, mesh_renderer::MeshSceneQueries::RaycastTriangles(world, registry, { {0.25f,0.25f,1.f},{0.f,0.f,-1.f} }, 10.f, preciseHit));
    CHECK_EQ(ctx, preciseHit.entity, e);
    CHECK(ctx, preciseHit.distance >= 0.9f && preciseHit.distance <= 1.1f);

    auto overlaps = queries.OverlapSphere({ {0.5f,0.5f,0.f}, 1.f });
    CHECK_EQ(ctx, overlaps.size(), 1u);
    if (!overlaps.empty()) CHECK_EQ(ctx, overlaps[0], e);

    RaycastHit sweep{};
    CHECK(ctx, queries.SweepSphere({ {-2.f,0.5f,0.f}, 0.5f }, { 3.f,0.f,0.f }, sweep));
    CHECK_EQ(ctx, sweep.entity, e);
}

static void TestRaySphereReportsOriginInsideAsImmediateHit(test::TestContext& ctx)
{
    float t = -1.f;
    CHECK(ctx, SceneQueries::IntersectRaySphere(
        { {0.f,0.f,0.f},{0.f,0.f,-1.f} },
        { {0.f,0.f,0.f}, 100.f },
        10.f,
        t));
    CHECK(ctx, t == 0.f);
}

static void TestRaySphereKeepsEntryDistancePrecisionFarAway(test::TestContext& ctx)
{
    const math::Vec3 center{100.f, 0.f, -100000.f};
    const math::Vec3 dir = center.Normalized();
    const float centerDistance = center.Length();

    float t = -1.f;
    CHECK(ctx, SceneQueries::IntersectRaySphere(
        { {0.f,0.f,0.f}, dir },
        { center, 0.5f },
        centerDistance + 10.f,
        t));
    CHECK(ctx, t < centerDistance - 0.25f);
    CHECK(ctx, t > centerDistance - 0.75f);
}

static void TestRaycastTrianglesUsesNonIndexedTriangleList(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry componentRegistry = CreateAssetCollisionRegistry();
    ecs::World world(componentRegistry);
    Scene scene(world);
    AssetRegistry registry;

    auto mesh = std::make_unique<MeshAsset>();
    mesh->state = AssetState::Loaded;
    SubMeshData sm;
    sm.positions = { 0.f,0.f,0.f, 1.f,0.f,0.f, 0.f,1.f,0.f };
    mesh->submeshes.push_back(sm);
    MeshHandle mh = registry.GetOrAddMesh("nonindexed.mesh", std::move(mesh));

    EntityID e = scene.CreateEntity("NonIndexedTri");
    world.Add<MeshComponent>(e, mh);
    world.Add<BoundsComponent>(e);
    scene.PropagateTransforms();
    mesh_renderer::UpdateLocalBoundsFromMeshes(world, registry);
    BoundsSystem boundsSystem;
    boundsSystem.Update(world);

    RaycastHit hit{};
    CHECK(ctx, mesh_renderer::MeshSceneQueries::RaycastTriangles(
        world, registry, { {0.25f,0.25f,1.f},{0.f,0.f,-1.f} }, 10.f, hit));
    CHECK_EQ(ctx, hit.entity, e);
    CHECK(ctx, hit.distance >= 0.9f && hit.distance <= 1.1f);
}

static void TestMeshCollisionPipelinePrefersPreciseTriangleOverBoundsFalsePositive(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry componentRegistry = CreateAssetCollisionRegistry();
    ecs::World world(componentRegistry);
    Scene scene(world);
    AssetRegistry registry;

    auto falsePositiveMesh = std::make_unique<MeshAsset>();
    falsePositiveMesh->state = AssetState::Loaded;
    SubMeshData falsePositiveSubmesh;
    falsePositiveSubmesh.positions = { 10.f,0.f,0.f, 11.f,0.f,0.f, 10.f,1.f,0.f };
    falsePositiveSubmesh.indices = { 0u, 1u, 2u };
    falsePositiveMesh->submeshes.push_back(falsePositiveSubmesh);
    MeshHandle falsePositiveHandle = registry.GetOrAddMesh("false_positive.mesh", std::move(falsePositiveMesh));

    EntityID falsePositive = scene.CreateEntity("BoundsOnlyFalsePositive");
    world.Add<MeshComponent>(falsePositive, falsePositiveHandle);
    auto& falseBounds = world.Add<BoundsComponent>(falsePositive);
    falseBounds.centerLocal = { 0.f, 0.f, 0.f };
    falseBounds.extentsLocal = { 20.f, 20.f, 20.f };

    auto preciseMesh = std::make_unique<MeshAsset>();
    preciseMesh->state = AssetState::Loaded;
    SubMeshData preciseSubmesh;
    preciseSubmesh.positions = { 0.f,0.f,-1.f, 1.f,0.f,-1.f, 0.f,1.f,-1.f };
    preciseSubmesh.indices = { 0u, 1u, 2u };
    preciseMesh->submeshes.push_back(preciseSubmesh);
    MeshHandle preciseHandle = registry.GetOrAddMesh("precise.mesh", std::move(preciseMesh));

    EntityID precise = scene.CreateEntity("PreciseTri");
    world.Add<MeshComponent>(precise, preciseHandle);
    auto& preciseBounds = world.Add<BoundsComponent>(precise);
    preciseBounds.centerLocal = { 0.5f, 0.5f, -1.f };
    preciseBounds.extentsLocal = { 0.5f, 0.5f, 0.1f };

    scene.PropagateTransforms();
    BoundsSystem boundsSystem;
    boundsSystem.Update(world);

    mesh_renderer::MeshCollisionPipeline pipeline;
    pipeline.Build(world);

    RaycastHit hit{};
    mesh_renderer::MeshCollisionRaycastStats stats{};
    CHECK(ctx, pipeline.Raycast(
        world, registry, { {0.25f,0.25f,1.f},{0.f,0.f,-1.f} }, 10.f, hit, {}, &stats));
    CHECK_EQ(ctx, hit.entity, precise);
    CHECK(ctx, hit.distance >= 1.9f && hit.distance <= 2.1f);
    CHECK_EQ(ctx, stats.broadphaseCandidates, 2u);
    CHECK_EQ(ctx, stats.triangleTests, 2u);
}

static void TestMeshCollisionPipelineCanFallbackToBoundsAfterTriangleMiss(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry componentRegistry = CreateAssetCollisionRegistry();
    ecs::World world(componentRegistry);
    Scene scene(world);
    AssetRegistry registry;

    auto mesh = std::make_unique<MeshAsset>();
    mesh->state = AssetState::Loaded;
    SubMeshData submesh;
    submesh.positions = {
        1001.f, 1.f, -100000.f,
        1002.f, 1.f, -100000.f,
        1001.f, 2.f, -100000.f
    };
    submesh.indices = { 0u, 1u, 2u };
    mesh->submeshes.push_back(submesh);
    MeshHandle handle = registry.GetOrAddMesh("far_bounds_fallback.mesh", std::move(mesh));

    EntityID entity = scene.CreateEntity("FarBoundsFallback");
    world.Add<MeshComponent>(entity, handle);
    auto& bounds = world.Add<BoundsComponent>(entity);
    bounds.centerLocal = { 1000.f, 0.f, -100000.f };
    bounds.extentsLocal = { 2.f, 2.f, 2.f };

    scene.PropagateTransforms();
    BoundsSystem boundsSystem;
    boundsSystem.Update(world);

    mesh_renderer::MeshCollisionPipeline pipeline;
    pipeline.Build(world);

    const math::Vec3 center = bounds.centerWorld;
    const collision::Ray ray{ {0.f, 0.f, 0.f}, center.Normalized() };

    collision::RaycastHit preciseOnlyHit{};
    CHECK(ctx, !pipeline.Raycast(world, registry, ray, 200000.f, preciseOnlyHit));

    mesh_renderer::MeshCollisionRaycastOptions options{};
    options.boundsFallbackAfterTriangleMiss = true;
    collision::RaycastHit fallbackHit{};
    CHECK(ctx, pipeline.Raycast(world, registry, ray, 200000.f, fallbackHit, options));
    CHECK_EQ(ctx, fallbackHit.entity, entity);
}

static void TestMeshCollisionPipelineBoundsFallbackDoesNotHidePreciseHit(test::TestContext& ctx)
{
    // Editor-Picking-Konfiguration: grosse AABB umschliesst den Strahlursprung
    // (boundsDistance == 0), ihre Dreiecke werden aber verfehlt. Der echte
    // Dreieckstreffer dahinter muss trotzdem gewinnen.
    ecs::ComponentMetaRegistry componentRegistry = CreateAssetCollisionRegistry();
    ecs::World world(componentRegistry);
    Scene scene(world);
    AssetRegistry registry;

    auto bigMesh = std::make_unique<MeshAsset>();
    bigMesh->state = AssetState::Loaded;
    SubMeshData bigSubmesh;
    bigSubmesh.positions = { 10.f,0.f,0.f, 11.f,0.f,0.f, 10.f,1.f,0.f };
    bigSubmesh.indices = { 0u, 1u, 2u };
    bigMesh->submeshes.push_back(bigSubmesh);
    MeshHandle bigHandle = registry.GetOrAddMesh("big_bounds.mesh", std::move(bigMesh));

    EntityID big = scene.CreateEntity("BigBounds");
    world.Add<MeshComponent>(big, bigHandle);
    auto& bigBounds = world.Add<BoundsComponent>(big);
    bigBounds.centerLocal = { 0.f, 0.f, 0.f };
    bigBounds.extentsLocal = { 20.f, 20.f, 20.f };

    auto preciseMesh = std::make_unique<MeshAsset>();
    preciseMesh->state = AssetState::Loaded;
    SubMeshData preciseSubmesh;
    preciseSubmesh.positions = { 0.f,0.f,-1.f, 1.f,0.f,-1.f, 0.f,1.f,-1.f };
    preciseSubmesh.indices = { 0u, 1u, 2u };
    preciseMesh->submeshes.push_back(preciseSubmesh);
    MeshHandle preciseHandle = registry.GetOrAddMesh("precise_behind.mesh", std::move(preciseMesh));

    EntityID precise = scene.CreateEntity("PreciseBehind");
    world.Add<MeshComponent>(precise, preciseHandle);
    auto& preciseBounds = world.Add<BoundsComponent>(precise);
    preciseBounds.centerLocal = { 0.5f, 0.5f, -1.f };
    preciseBounds.extentsLocal = { 0.5f, 0.5f, 0.1f };

    scene.PropagateTransforms();
    BoundsSystem boundsSystem;
    boundsSystem.Update(world);

    mesh_renderer::MeshCollisionPipeline pipeline;
    pipeline.Build(world);

    mesh_renderer::MeshCollisionRaycastOptions options{};
    options.boundsFallbackAfterTriangleMiss = true;

    RaycastHit hit{};
    CHECK(ctx, pipeline.Raycast(
        world, registry, { {0.25f,0.25f,1.f},{0.f,0.f,-1.f} }, 10.f, hit, options));
    CHECK_EQ(ctx, hit.entity, precise);
    CHECK(ctx, hit.distance >= 1.9f && hit.distance <= 2.1f);

    // Strahl ins Leere: dann greift der Fallback auf die grosse Bounds.
    RaycastHit fallbackHit{};
    CHECK(ctx, pipeline.Raycast(
        world, registry, { {-5.f,-5.f,1.f},{0.f,0.f,-1.f} }, 10.f, fallbackHit, options));
    CHECK_EQ(ctx, fallbackHit.entity, big);
}

static void TestRayTriangleHitsTinyTriangle(test::TestContext& ctx)
{
    const float s = 1e-3f;
    const Triangle tri{ {0.f,0.f,0.f}, {s,0.f,0.f}, {0.f,s,0.f} };
    float t = -1.f;
    math::Vec3 n{};
    CHECK(ctx, SceneQueries::IntersectRayTriangle(
        { {0.25f * s, 0.25f * s, 1.f}, {0.f,0.f,-1.f} }, tri, 10.f, t, n));
    CHECK(ctx, t >= 0.99f && t <= 1.01f);
}

static void TestMeshBoundsDirtyFlagPreservesWorldRebuild(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry componentRegistry = CreateAssetCollisionRegistry();
    ecs::World world(componentRegistry);
    Scene scene(world);
    AssetRegistry registry;

    auto mesh = std::make_unique<MeshAsset>();
    mesh->state = AssetState::Loaded;
    SubMeshData sm;
    sm.positions = { 0.f,0.f,0.f, 2.f,0.f,0.f, 0.f,4.f,0.f };
    sm.indices = { 0,1,2 };
    mesh->submeshes.push_back(sm);
    MeshHandle mh = registry.GetOrAddMesh("dirty_bounds.mesh", std::move(mesh));

    EntityID e = scene.CreateEntity("DirtyBounds");
    world.Add<MeshComponent>(e, mh);
    auto& bounds = world.Add<BoundsComponent>(e);
    bounds.centerLocal = { 0.f, 0.f, 0.f };
    bounds.extentsLocal = { 1.f, 1.f, 1.f };
    bounds.centerWorld = { 0.f, 0.f, 0.f };
    bounds.extentsWorld = { 1.f, 1.f, 1.f };
    bounds.localDirty = true;

    scene.PropagateTransforms();

    mesh_renderer::UpdateLocalBoundsFromMeshes(world, registry);
    CHECK(ctx, world.Get<BoundsComponent>(e) != nullptr);
    CHECK(ctx, world.Get<BoundsComponent>(e)->localDirty);

    BoundsSystem boundsSystem;
    boundsSystem.Update(world);

    const BoundsComponent* updated = world.Get<BoundsComponent>(e);
    CHECK(ctx, updated != nullptr);
    CHECK(ctx, updated != nullptr && !updated->localDirty);
    CHECK(ctx, updated != nullptr && std::fabs(updated->centerLocal.x - 1.f) < 1e-6f);
    CHECK(ctx, updated != nullptr && std::fabs(updated->centerLocal.y - 2.f) < 1e-6f);
    CHECK(ctx, updated != nullptr && std::fabs(updated->extentsLocal.x - 1.f) < 1e-6f);
    CHECK(ctx, updated != nullptr && std::fabs(updated->extentsLocal.y - 2.f) < 1e-6f);
    CHECK(ctx, updated != nullptr && std::fabs(updated->centerWorld.x - 1.f) < 1e-6f);
    CHECK(ctx, updated != nullptr && std::fabs(updated->centerWorld.y - 2.f) < 1e-6f);
    CHECK(ctx, updated != nullptr && std::fabs(updated->extentsWorld.x - 1.f) < 1e-6f);
    CHECK(ctx, updated != nullptr && std::fabs(updated->extentsWorld.y - 2.f) < 1e-6f);
}

static bool NearVec3(const math::Vec3& a, const math::Vec3& b, float tolerance = 1e-5f)
{
    return std::fabs(a.x - b.x) <= tolerance && std::fabs(a.y - b.y) <= tolerance &&
           std::fabs(a.z - b.z) <= tolerance;
}

// ComputeCurrentWorldBounds gives what TransformSystem::Update + BoundsSystem::Update
// write, already before they run (dirty), and the same value after them.
static void TestComputeCurrentWorldBoundsMatchesSystems(test::TestContext& ctx)
{
    ecs::ComponentMetaRegistry componentRegistry = CreateAssetCollisionRegistry();
    ecs::World world(componentRegistry);

    const auto spawn = [&](EntityID parent, const math::Vec3& position, const math::Vec3& eulerDeg,
                           const math::Vec3& scale) {
        const EntityID e = world.CreateEntity();
        auto& tc = world.Add<TransformComponent>(e);
        tc.localPosition = position;
        tc.localRotation = math::Quat::FromEulerDeg(eulerDeg.x, eulerDeg.y, eulerDeg.z);
        tc.localScale = scale;
        tc.dirty = true;
        world.Add<WorldTransformComponent>(e);
        auto& b = world.Add<BoundsComponent>(e);
        b.centerLocal = { 0.2f, -0.3f, 0.1f };
        b.extentsLocal = { 1.f, 0.5f, 2.f };
        b.localDirty = true;
        if (parent.IsValid())
            world.Add<ParentComponent>(e, ParentComponent{ parent });
        return e;
    };
    const EntityID root = spawn(NULL_ENTITY, { 1.f, 2.f, 3.f }, { 20.f, 45.f, 10.f }, { 2.f, 1.f, 0.5f });
    const EntityID mid  = spawn(root, { 1.f, 0.f, -2.f }, { 0.f, 30.f, -15.f }, { 1.f, 3.f, 1.f });
    const EntityID leaf = spawn(mid, { 0.5f, 1.f, 0.f }, { 10.f, 0.f, 70.f }, { 1.5f, 0.5f, 2.f });
    const EntityID chain[] = { root, mid, leaf };

    TransformSystem transforms;
    BoundsSystem boundsSystem;

    // Fresh values while dirty == what the systems write == fresh values afterwards.
    const auto checkAgainstSystems = [&]() {
        math::Vec3 freshCenter[3]{}, freshExtents[3]{};
        for (int i = 0; i < 3; ++i)
            CHECK(ctx, BoundsSystem::ComputeCurrentWorldBounds(world, chain[i], freshCenter[i], freshExtents[i]));
        transforms.Update(world);
        boundsSystem.Update(world);
        for (int i = 0; i < 3; ++i)
        {
            const BoundsComponent* b = world.Get<BoundsComponent>(chain[i]);
            CHECK(ctx, b && NearVec3(b->centerWorld, freshCenter[i]) && NearVec3(b->extentsWorld, freshExtents[i]));
            math::Vec3 c{}, e{};
            CHECK(ctx, BoundsSystem::ComputeCurrentWorldBounds(world, chain[i], c, e) &&
                       NearVec3(c, freshCenter[i]) && NearVec3(e, freshExtents[i]));
        }
    };

    checkAgainstSystems();   // first update: everything dirty

    // Reads only: no flag or stored value changes.
    world.Get<TransformComponent>(mid)->localPosition = { -2.f, 1.f, 4.f };
    world.Get<TransformComponent>(mid)->dirty = true;
    {
        const math::Vec3 storedLeafCenter = world.Get<BoundsComponent>(leaf)->centerWorld;
        math::Vec3 c{}, e{};
        CHECK(ctx, BoundsSystem::ComputeCurrentWorldBounds(world, leaf, c, e));
        CHECK(ctx, !NearVec3(c, storedLeafCenter, 1e-3f));   // the parent moved: not the stored box
        CHECK(ctx, world.Get<TransformComponent>(mid)->dirty);
        CHECK(ctx, NearVec3(world.Get<BoundsComponent>(leaf)->centerWorld, storedLeafCenter, 0.f));
    }
    checkAgainstSystems();   // middle moved

    world.Get<TransformComponent>(root)->localRotation = math::Quat::FromEulerDeg(-35.f, 120.f, 5.f);
    world.Get<TransformComponent>(root)->dirty = true;
    checkAgainstSystems();   // root rotated

    world.Get<BoundsComponent>(leaf)->extentsLocal = { 0.25f, 3.f, 1.f };
    world.Get<BoundsComponent>(leaf)->localDirty = true;
    checkAgainstSystems();   // local bounds changed

    // Detached without dirty: the leaf is a root now, its stored box was computed
    // as a child. The fresh value is the root value (as ComputeCurrentWorldTransform).
    world.Remove<ParentComponent>(leaf);
    {
        math::Vec3 c{}, e{}, expectedCenter{}, expectedExtents{};
        CHECK(ctx, BoundsSystem::ComputeCurrentWorldBounds(world, leaf, c, e));
        const BoundsComponent* b = world.Get<BoundsComponent>(leaf);
        BoundsSystem::TransformAABB(b->centerLocal, b->extentsLocal,
                                    TransformSystem::ComputeCurrentWorldTransform(world, leaf).matrix,
                                    expectedCenter, expectedExtents);
        CHECK(ctx, NearVec3(c, expectedCenter) && NearVec3(e, expectedExtents));
    }

    // Fallback: only a WorldTransformComponent -> its stored matrix.
    {
        const EntityID e = world.CreateEntity();
        auto& wt = world.Add<WorldTransformComponent>(e);
        wt.matrix = math::Mat4::TRS({ 5.f, -1.f, 2.f }, math::Quat::FromEulerDeg(0.f, 90.f, 0.f), { 2.f, 1.f, 1.f });
        auto& b = world.Add<BoundsComponent>(e);
        b.centerLocal = { 1.f, 0.f, 0.f };
        b.extentsLocal = { 1.f, 2.f, 3.f };
        b.centerWorld = { 99.f, 99.f, 99.f };   // stale stored value, not used
        math::Vec3 c{}, ext{}, expectedCenter{}, expectedExtents{};
        BoundsSystem::TransformAABB(b.centerLocal, b.extentsLocal, wt.matrix, expectedCenter, expectedExtents);
        CHECK(ctx, BoundsSystem::ComputeCurrentWorldBounds(world, e, c, ext));
        CHECK(ctx, NearVec3(c, expectedCenter) && NearVec3(ext, expectedExtents));
    }
    // Fallback: no transform at all -> the stored world box.
    {
        const EntityID e = world.CreateEntity();
        auto& b = world.Add<BoundsComponent>(e);
        b.centerWorld = { 7.f, 8.f, 9.f };
        b.extentsWorld = { 0.5f, 1.5f, 2.5f };
        math::Vec3 c{}, ext{};
        CHECK(ctx, BoundsSystem::ComputeCurrentWorldBounds(world, e, c, ext));
        CHECK(ctx, NearVec3(c, { 7.f, 8.f, 9.f }, 0.f) && NearVec3(ext, { 0.5f, 1.5f, 2.5f }, 0.f));
    }
    // No BoundsComponent / dead entity -> false.
    {
        const EntityID plain = world.CreateEntity();
        world.Add<TransformComponent>(plain);
        world.Add<WorldTransformComponent>(plain);
        math::Vec3 c{}, ext{};
        CHECK(ctx, !BoundsSystem::ComputeCurrentWorldBounds(world, plain, c, ext));
        world.DestroyEntity(root);
        CHECK(ctx, !BoundsSystem::ComputeCurrentWorldBounds(world, root, c, ext));
    }
}

static void TestSceneDirectiveRegistrySupportsMultipleHandlers(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "krom_scene_directive_registry_test";
    fs::create_directories(root);

    {
        std::ofstream(root / "tri.mesh") << "v 0 0 0\nv 1 0 0\nv 0 1 0\ni 0 1 2\n";
        std::ofstream(root / "test.vert") << "void main(){}\n";
        std::ofstream(root / "test.frag") << "void main(){}\n";
        std::ofstream(root / "mat.mat") << "vertex test.vert\nfragment test.frag\nvec4 tint 1 0 0 1\n";
        std::ofstream(root / "scene.scene")
            << "entity Cube\n"
            << "mesh tri.mesh\n"
            << "material mat.mat\n"
            << "inactive true\n";
    }

    ecs::ComponentMetaRegistry componentRegistry = CreateAssetCollisionRegistry();
    ecs::World world(componentRegistry);
    Scene scene(world);

    AssetRegistry registry;
    AssetPipeline pipeline(registry, nullptr);
    pipeline.SetAssetRoot(root);
    mesh_renderer::ConfigureAssetPipeline(pipeline);
    pipeline.RegisterSceneDirectiveHandler(
        [](const std::string& directive,
           const std::vector<std::string>& parts,
           const AssetPipeline::SceneDirectiveContext& context) -> bool
        {
            if (directive != "inactive" || parts.size() < 2)
                return false;

            if (!context.world.Has<ActiveComponent>(context.entity))
                context.world.Add<ActiveComponent>(context.entity);

            context.world.Get<ActiveComponent>(context.entity)->active = !(parts[1] == "1" || parts[1] == "true");
            return true;
        });

    CHECK(ctx, pipeline.LoadScene("scene.scene", scene));
    CHECK_EQ(ctx, world.EntityCount(), 1u);

    EntityID found = NULL_ENTITY;
    world.View<MeshComponent, MaterialComponent, ActiveComponent>(
        [&](EntityID entity,
            const MeshComponent& mesh,
            const MaterialComponent& material,
            const ActiveComponent& active)
    {
        found = entity;
        CHECK(ctx, mesh.mesh.IsValid());
        CHECK(ctx, material.material.IsValid());
        CHECK(ctx, !active.active);
    });

    CHECK(ctx, found != NULL_ENTITY);
    fs::remove_all(root);
}

// ─── AssetPipeline: glTF materialHandles ─────────────────────────────────────

static void TestAssetPipelineGltfMaterialHandlesRegistered(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "krom_gltf_pipeline_mat_test";
    std::error_code cleanupError;
    fs::remove_all(root, cleanupError);
    fs::create_directories(root);

    {
        const float    positions[] = { 0.f,0.f,0.f,  1.f,0.f,0.f,  0.f,1.f,0.f };
        const uint32_t indices[]   = { 0u, 1u, 2u };
        std::ofstream bin(root / "mesh.bin", std::ios::binary);
        bin.write(reinterpret_cast<const char*>(positions), sizeof(positions));
        bin.write(reinterpret_cast<const char*>(indices),   sizeof(indices));
    }
    {
        std::ofstream out(root / "mesh.gltf");
        out << "{\n"
               "  \"asset\": { \"version\": \"2.0\" },\n"
               "  \"buffers\": [ { \"uri\": \"mesh.bin\", \"byteLength\": 48 } ],\n"
               "  \"bufferViews\": [\n"
               "    { \"buffer\": 0, \"byteOffset\":  0, \"byteLength\": 36, \"target\": 34962 },\n"
               "    { \"buffer\": 0, \"byteOffset\": 36, \"byteLength\": 12, \"target\": 34963 }\n"
               "  ],\n"
               "  \"accessors\": [\n"
               "    { \"bufferView\": 0, \"componentType\": 5126, \"count\": 3, \"type\": \"VEC3\",\n"
               "      \"min\": [0,0,0], \"max\": [1,1,0] },\n"
               "    { \"bufferView\": 1, \"componentType\": 5125, \"count\": 3, \"type\": \"SCALAR\" }\n"
               "  ],\n"
               "  \"materials\": [ { \"name\": \"TestMat\",\n"
               "    \"pbrMetallicRoughness\": {\n"
               "      \"baseColorFactor\": [1.0, 0.5, 0.25, 1.0],\n"
               "      \"metallicFactor\": 0.3,\n"
               "      \"roughnessFactor\": 0.7\n"
               "    } } ],\n"
               "  \"meshes\": [ { \"primitives\": [ {\n"
               "    \"attributes\": { \"POSITION\": 0 },\n"
               "    \"indices\": 1,\n"
               "    \"material\": 0\n"
               "  } ] } ],\n"
               "  \"nodes\": [ { \"mesh\": 0 } ],\n"
               "  \"scene\": 0,\n"
               "  \"scenes\": [ { \"nodes\": [0] } ]\n"
               "}\n";
    }

    {
        GltfImporter importer;
        ImportedAssetBundle bundle = importer.Import(PathToUtf8(root / "mesh.gltf"));
        CHECK(ctx, bundle.Ok());
        CHECK_EQ(ctx, bundle.meshes.size(), 1u);
        CHECK_EQ(ctx, bundle.materials.size(), 1u);
        if (!bundle.materials.empty())
            CHECK(ctx, bundle.materials[0].debugName == std::string("TestMat"));
    }

    AssetRegistry registry;
    AssetPipeline pipeline(registry);
    pipeline.RegisterMeshImporter(std::make_unique<GltfImporter>());

    const MeshHandle mh = pipeline.LoadMesh(PathToUtf8(root / "mesh.gltf"));
    CHECK(ctx, mh.IsValid());

    const MeshAsset* mesh = registry.meshes.Get(mh);
    CHECK(ctx, mesh != nullptr);
    if (!mesh) { fs::remove_all(root); return; }

    CHECK_EQ(ctx, mesh->materialHandles.size(), 1u);
    CHECK_EQ(ctx, mesh->submeshes.size(), 1u);
    if (!mesh->submeshes.empty())
        CHECK_EQ(ctx, mesh->submeshes[0].materialIndex, 0u);

    if (!mesh->materialHandles.empty())
    {
        const MaterialHandle matH = mesh->materialHandles[0];
        CHECK(ctx, matH.IsValid());

        const MaterialAsset* mat = registry.materials.Get(matH);
        CHECK(ctx, mat != nullptr);
        if (mat)
        {
            CHECK(ctx, mat->debugName == std::string("TestMat"));
            const auto Near = [](float a, float b){ return std::fabs(a - b) <= 1e-5f; };
            CHECK(ctx, Near(mat->baseColorFactor.x, 1.0f));
            CHECK(ctx, Near(mat->baseColorFactor.y, 0.5f));
            CHECK(ctx, Near(mat->metallicFactor, 0.3f));
            CHECK(ctx, Near(mat->roughnessFactor, 0.7f));
            CHECK(ctx, !mat->baseColorTexture.texture.IsValid());
            CHECK(ctx, mat->baseColorTexture.path.empty());
        }
    }

    fs::remove_all(root);
}

// ComputeBounds caches its result and still sees every kind of geometry change.
static void TestMeshBoundsCacheFollowsGeometryChanges(test::TestContext& ctx)
{
    MeshAsset mesh;
    SubMeshData sm;
    sm.positions = { 0.f,0.f,0.f, 1.f,2.f,3.f };
    mesh.submeshes.push_back(sm);

    math::Vec3 lo{}, hi{};
    mesh.ComputeBounds(lo, hi);
    CHECK(ctx, hi.x == 1.f && hi.y == 2.f && hi.z == 3.f);

    // Appended vertex (krom.h AddVertex): the array size changes.
    mesh.submeshes[0].positions.insert(mesh.submeshes[0].positions.end(), { 5.f, 0.f, 0.f });
    mesh.ComputeBounds(lo, hi);
    CHECK(ctx, hi.x == 5.f);

    // In-place edit: only seen after InvalidateBounds().
    mesh.submeshes[0].positions[0] = -4.f;
    mesh.InvalidateBounds();
    mesh.ComputeBounds(lo, hi);
    CHECK(ctx, lo.x == -4.f);

    // New submesh and new revision (reload).
    SubMeshData extra;
    extra.positions = { 0.f, 9.f, 0.f };
    mesh.submeshes.push_back(extra);
    mesh.ComputeBounds(lo, hi);
    CHECK(ctx, hi.y == 9.f);
    mesh.submeshes[1].positions[1] = 7.f;
    ++mesh.geometryRevision;
    mesh.ComputeBounds(lo, hi);
    CHECK(ctx, hi.y == 7.f);

    // Unchanged geometry: same result from the cache.
    math::Vec3 lo2{}, hi2{};
    mesh.ComputeBounds(lo2, hi2);
    CHECK(ctx, lo2 == lo && hi2 == hi);
}

int RunAssetsCollisionTests()
{
    test::TestSuite suite("AssetsCollision");
    suite.Add("AssetPipelineLoadAndReload", TestAssetPipelineLoadAndReload)
        .Add("Shader caches build through the pool", TestShaderCachesBuildThroughPool)
        .Add("UTF-8 paths round-trip to disk", TestUtf8PathsRoundTripToDisk)
        .Add("KMesh round-trip", TestKMeshRoundTrip)
        .Add("KMesh raw fast path fills interleaved bytes", TestKMeshRawFastPathFillsInterleavedBytes)
        .Add("KMesh rejects corrupt counts", TestKMeshRejectsCorruptCounts)
        .Add("Vertex layout contract preserves KMesh offsets", TestVertexLayoutContractPreservesKMeshOffsets)
        .Add("Vertex layout contract rejects missing required semantics", TestVertexLayoutContractRejectsMissingRequiredSemantics)
        .Add("SceneQueries", TestSceneQueries)
        .Add("RaySphere reports origin inside as immediate hit", TestRaySphereReportsOriginInsideAsImmediateHit)
        .Add("RaySphere keeps entry distance precision far away", TestRaySphereKeepsEntryDistancePrecisionFarAway)
        .Add("RaycastTriangles uses non-indexed triangle list", TestRaycastTrianglesUsesNonIndexedTriangleList)
        .Add("MeshCollisionPipeline prefers precise triangle over bounds false positive", TestMeshCollisionPipelinePrefersPreciseTriangleOverBoundsFalsePositive)
        .Add("MeshCollisionPipeline can fallback to bounds after triangle miss", TestMeshCollisionPipelineCanFallbackToBoundsAfterTriangleMiss)
        .Add("MeshCollisionPipeline bounds fallback does not hide precise hit", TestMeshCollisionPipelineBoundsFallbackDoesNotHidePreciseHit)
        .Add("Ray-triangle hits tiny triangle", TestRayTriangleHitsTinyTriangle)
        .Add("MeshBounds dirty flag preserves world rebuild", TestMeshBoundsDirtyFlagPreservesWorldRebuild)
        .Add("Mesh bounds cache follows geometry changes", TestMeshBoundsCacheFollowsGeometryChanges)
        .Add("ComputeCurrentWorldBounds matches the transform and bounds systems", TestComputeCurrentWorldBoundsMatchesSystems)
        .Add("Scene directive registry supports multiple handlers", TestSceneDirectiveRegistrySupportsMultipleHandlers)
        .Add("AssetPipeline glTF materialHandles registered", TestAssetPipelineGltfMaterialHandlesRegistered);
    return suite.Run();
}
