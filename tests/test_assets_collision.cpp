#include "TestFramework.hpp"
#include "core/PathUtf8.hpp"
#include "addons/mesh_renderer/MeshRendererComponents.hpp"
#include "assets/AssetPipeline.hpp"
#include "assets/KMeshSerializer.hpp"
#include "assets/KMeshFormat.hpp"
#include "assets/TextureImporter.hpp"
#include "assets/PreparedTexture.hpp"
#include "renderer/TextureFormatUtils.hpp"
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
#include <algorithm>
#include <cstdint>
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


// The mip chain as TextureImporter built it before it used lookup tables: every
// channel through std::pow. The table version must give the same bytes.
std::vector<uint8_t> ReferenceMipChainRGBA8(const std::vector<uint8_t>& base, uint32_t width, uint32_t height,
                                            const TextureMetadata& metadata, uint32_t& outMipLevels)
{
    const auto srgbToLinear = [](float v) {
        v = std::clamp(v, 0.0f, 1.0f);
        return (v <= 0.04045f) ? (v / 12.92f) : std::pow((v + 0.055f) / 1.055f, 2.4f);
    };
    const auto linearToSrgb = [](float v) {
        v = std::clamp(v, 0.0f, 1.0f);
        return (v <= 0.0031308f) ? (v * 12.92f) : (1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f);
    };
    struct F3 { float x, y, z; };
    const auto normalize = [](F3 v) -> F3 {
        const float len2 = v.x * v.x + v.y * v.y + v.z * v.z;
        if (len2 <= 1e-12f)
            return { 0.0f, 0.0f, 1.0f };
        const float invLen = 1.0f / std::sqrt(len2);
        return { v.x * invLen, v.y * invLen, v.z * invLen };
    };

    outMipLevels = 1u;
    if (!metadata.generateMipmaps || (width == 1u && height == 1u))
        return base;
    for (uint32_t w = width, h = height; w > 1u || h > 1u; w = std::max(1u, w >> 1u), h = std::max(1u, h >> 1u))
        ++outMipLevels;

    std::vector<uint8_t> packed = base;
    std::vector<uint8_t> prev = base;
    uint32_t pw = width, ph = height;
    for (uint32_t mip = 1u; mip < outMipLevels; ++mip)
    {
        const uint32_t dw = std::max(1u, pw >> 1u), dh = std::max(1u, ph >> 1u);
        std::vector<uint8_t> next(static_cast<size_t>(dw) * dh * 4u, 0u);
        const auto at = [&](uint32_t x, uint32_t y) { return (static_cast<size_t>(y) * pw + x) * 4u; };
        for (uint32_t y = 0u; y < dh; ++y)
            for (uint32_t x = 0u; x < dw; ++x)
            {
                const uint32_t x0 = std::min(pw - 1u, x * 2u), x1 = std::min(pw - 1u, x * 2u + 1u);
                const uint32_t y0 = std::min(ph - 1u, y * 2u), y1 = std::min(ph - 1u, y * 2u + 1u);
                const size_t s[4] = { at(x0, y0), at(x1, y0), at(x0, y1), at(x1, y1) };
                const size_t d = (static_cast<size_t>(y) * dw + x) * 4u;
                if (metadata.semantic == TextureSemantic::Normal)
                {
                    F3 n[4];
                    for (int i = 0; i < 4; ++i)
                        n[i] = normalize({ prev[s[i]] / 255.0f * 2.0f - 1.0f,
                                           prev[s[i] + 1u] / 255.0f * 2.0f - 1.0f,
                                           prev[s[i] + 2u] / 255.0f * 2.0f - 1.0f });
                    const F3 avg = normalize({ 0.25f * (n[0].x + n[1].x + n[2].x + n[3].x),
                                               0.25f * (n[0].y + n[1].y + n[2].y + n[3].y),
                                               0.25f * (n[0].z + n[1].z + n[2].z + n[3].z) });
                    next[d + 0u] = static_cast<uint8_t>(std::clamp((avg.x * 0.5f + 0.5f) * 255.0f + 0.5f, 0.0f, 255.0f));
                    next[d + 1u] = static_cast<uint8_t>(std::clamp((avg.y * 0.5f + 0.5f) * 255.0f + 0.5f, 0.0f, 255.0f));
                    next[d + 2u] = static_cast<uint8_t>(std::clamp((avg.z * 0.5f + 0.5f) * 255.0f + 0.5f, 0.0f, 255.0f));
                    next[d + 3u] = static_cast<uint8_t>((prev[s[0] + 3u] + prev[s[1] + 3u] + prev[s[2] + 3u] + prev[s[3] + 3u] + 2u) / 4u);
                    continue;
                }
                for (uint32_t c = 0u; c < 4u; ++c)
                {
                    if (metadata.colorSpace == ColorSpace::SRGB && c < 3u)
                    {
                        const float avg = 0.25f * (srgbToLinear(prev[s[0] + c] / 255.0f) + srgbToLinear(prev[s[1] + c] / 255.0f)
                                                 + srgbToLinear(prev[s[2] + c] / 255.0f) + srgbToLinear(prev[s[3] + c] / 255.0f));
                        next[d + c] = static_cast<uint8_t>(std::clamp(linearToSrgb(avg) * 255.0f + 0.5f, 0.0f, 255.0f));
                    }
                    else
                        next[d + c] = static_cast<uint8_t>((prev[s[0] + c] + prev[s[1] + c] + prev[s[2] + c] + prev[s[3] + c] + 2u) / 4u);
                }
            }
        packed.insert(packed.end(), next.begin(), next.end());
        prev = std::move(next);
        pw = dw;
        ph = dh;
    }
    return packed;
}

// Float32 -> Float16 as TextureImporter converted HDR values before it worked on
// the bit pattern.
uint16_t ReferenceFloat32ToFloat16(float value)
{
    if (std::isnan(value))
        return 0x7E00u;
    if (std::isinf(value))
        return std::signbit(value) ? 0xFC00u : 0x7C00u;
    const float clamped = std::clamp(value, -65504.0f, 65504.0f);
    uint32_t bits = 0u;
    std::memcpy(&bits, &clamped, sizeof(bits));
    const uint32_t sign = (bits >> 16u) & 0x8000u;
    const uint32_t exp32 = (bits >> 23u) & 0xFFu;
    if (exp32 == 0u)
        return static_cast<uint16_t>(sign);
    const int32_t exp16 = static_cast<int32_t>(exp32) - 127 + 15;
    if (exp16 <= 0)
        return static_cast<uint16_t>(sign);
    if (exp16 >= 31)
        return static_cast<uint16_t>(sign | 0x7BFFu);
    uint32_t halfExp = static_cast<uint32_t>(exp16);
    uint32_t halfMant = ((bits & 0x7FFFFFu) + 0x00001000u) >> 13u;
    if (halfMant == 0x0400u)
    {
        halfMant = 0u;
        if (++halfExp >= 31u)
            return static_cast<uint16_t>(sign | 0x7BFFu);
    }
    return static_cast<uint16_t>(sign | (halfExp << 10u) | (halfMant & 0x03FFu));
}

void TestHdrTextureHalfConversionMatchesReference(test::TestContext& ctx)
{
    std::vector<uint32_t> values = {
        0x00000000u, 0x80000000u, 0x00000001u, 0x007FFFFFu, 0x00800000u, // zeros, denormals, smallest normal
        0x387FFFFFu, 0x38800000u, 0x33800000u, 0x3F800000u, 0xBF800000u, // half range edges, +-1
        0x3F7FF000u, 0x3F7FEFFFu, 0x477FE000u, 0x477FDFFFu, 0x477FF000u, // rounding carries, half max
        0x47800000u, 0xC7800000u, 0x7F7FFFFFu, 0x7F800000u, 0xFF800000u, // above the range, infinities
        0x7FC00000u, 0xFFC00000u, 0x7F800001u };                        // NaNs
    uint32_t seed = 777u;
    while (values.size() % 4u != 0u || values.size() < 4096u)
    {
        seed = seed * 1664525u + 1013904223u;
        values.push_back(seed);
    }

    DecodedImage image;
    image.width = static_cast<uint32_t>(values.size() / 4u);
    image.height = 1u;
    image.channelCount = 4u;
    image.format = DecodedImageFormat::RGBA32F;
    image.bytes.resize(values.size() * sizeof(float));
    std::memcpy(image.bytes.data(), values.data(), image.bytes.size());

    TextureImportRequest request{};
    request.sourcePath = "sky.hdr";
    TextureAsset texture;
    CHECK(ctx, TextureImporter::ImportDecodedImage(request, image, texture));
    CHECK_EQ(ctx, texture.pixelData.size(), values.size() * sizeof(uint16_t));
    if (texture.pixelData.size() != values.size() * sizeof(uint16_t))
        return;
    size_t mismatches = 0u;
    for (size_t i = 0u; i < values.size(); ++i)
    {
        float value = 0.0f;
        std::memcpy(&value, &values[i], sizeof(value));
        uint16_t half = 0u;
        std::memcpy(&half, texture.pixelData.data() + i * sizeof(uint16_t), sizeof(half));
        if (half != ReferenceFloat32ToFloat16(value) && mismatches++ < 5u)
            std::printf("# half differs for 0x%08X: 0x%04X\n", values[i], half);
    }
    CHECK_EQ(ctx, mismatches, size_t{0});
}

void TestTextureMipChainMatchesPerChannelReference(test::TestContext& ctx)
{
    uint32_t seed = 12345u;
    const auto random = [&] { seed = seed * 1664525u + 1013904223u; return static_cast<uint8_t>(seed >> 24u); };

    // Color (sRGB), normal map and linear data, each by file name; even, odd and
    // one-pixel-wide sizes.
    const char* names[] = { "albedo.png", "brick_normal.png", "brick_rough.png" };
    const uint32_t sizes[][2] = { { 512u, 512u }, { 37u, 19u }, { 1u, 7u }, { 6u, 1u } };
    for (const char* name : names)
    {
        for (const auto& size : sizes)
        {
            DecodedImage image;
            image.width = size[0];
            image.height = size[1];
            image.channelCount = 4u;
            image.format = DecodedImageFormat::RGBA8;
            image.bytes.resize(static_cast<size_t>(image.width) * image.height * 4u);
            if (image.width == 512u)
            {
                // Every 2x2 block of the first level holds the pair (a, b) per
                // channel, a and b over all 256 values: each average once.
                for (uint32_t y = 0u; y < image.height; ++y)
                    for (uint32_t x = 0u; x < image.width; ++x)
                    {
                        const uint32_t block = (y / 2u) * (image.width / 2u) + x / 2u;
                        const uint8_t a = static_cast<uint8_t>(block & 0xFFu);
                        const uint8_t b = static_cast<uint8_t>(block >> 8u);
                        const uint8_t v = (x & 1u) ? b : a;
                        uint8_t* p = image.bytes.data() + (static_cast<size_t>(y) * image.width + x) * 4u;
                        p[0] = v;
                        p[1] = static_cast<uint8_t>(255u - v);
                        p[2] = (y & 1u) ? a : b;
                        p[3] = random();
                    }
            }
            else
            {
                for (uint8_t& byte : image.bytes)
                    byte = random();
            }

            TextureImportRequest request{};
            request.sourcePath = name;
            TextureAsset texture;
            CHECK(ctx, TextureImporter::ImportDecodedImage(request, image, texture));
            uint32_t referenceLevels = 0u;
            const std::vector<uint8_t> reference =
                ReferenceMipChainRGBA8(image.bytes, image.width, image.height, texture.metadata, referenceLevels);
            CHECK_EQ(ctx, texture.mipLevels, referenceLevels);
            CHECK_EQ(ctx, texture.pixelData.size(), reference.size());
            const bool same = texture.pixelData == reference;
            if (!same)
                std::printf("# mip chain differs: %s %ux%u\n", name, image.width, image.height);
            CHECK(ctx, same);
        }
    }
}

} // namespace

static void TestPreparedTextures(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    namespace bc = engine::assets::prepared;
    using namespace engine::renderer;
    for (auto fmt : {Format::BC5_UNORM, Format::BC7_UNORM, Format::BC7_UNORM_SRGB})
    {
        const auto odd=ComputeTextureUploadLayout(fmt,9,7);
        CHECK_EQ(ctx,odd.rowPitch,48u);
        CHECK_EQ(ctx,odd.byteSize,96u);
        CHECK_EQ(ctx,ComputeTextureUploadLayout(fmt,3,5).byteSize,32u);
        CHECK_EQ(ctx,ComputeTextureUploadLayout(fmt,1,1).byteSize,16u);
    }
    struct Device : null_backend::NullDevice
    {
        bool supported=true, failCreate=false;
        Format format{};
        std::vector<size_t> uploaded;
        bool SupportsTextureFormat(Format f, ResourceUsage) const override
        {
            return supported || f!=Format::BC5_UNORM;
        }
        TextureHandle CreateTexture(const TextureDesc& d) override
        {
            if (failCreate && d.format==Format::BC5_UNORM) return {};
            format=d.format;
            return NullDevice::CreateTexture(d);
        }
        void UploadTextureData(TextureHandle,const void*,size_t bytes,uint32_t,uint32_t) override
        {
            uploaded.push_back(bytes);
        }
    };
    const auto root=fs::temp_directory_path()/("krom_bc_"+std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    for (int mode=0;mode<5;++mode)
    {
        AssetRegistry registry;
        Device device;
        CHECK(ctx,device.Initialize({}));
        device.supported=mode!=1;
        device.failCreate=mode==2;
        AssetPipeline pipeline(registry,&device);
        pipeline.SetAssetRoot(root);
        pipeline.SetExportRoot({},mode!=4);
        auto image=std::make_unique<TextureAsset>();
        image->width=image->height=8;
        image->mipLevels=4;
        image->format=TextureFormat::RGBA8_UNORM;
        image->metadata.colorSpace=ColorSpace::Linear;
        image->metadata.normalEncoding=NormalEncoding::RGB;
        image->loadRole=TextureLoadRole::NormalMap;
        image->state=AssetState::Loaded;
        image->gpuStatus.dirty=true;
        image->pixelData.assign(340,128);
        bc::Header header{};
        header.width=header.height=8;
        header.role=bc::Normal;
        header.levels=4;
        header.sourceCrc=bc::Checksum({image->pixelData.data(),256});
        std::vector<uint8_t> bytes(112,127);
        header.payloadCrc=bc::Checksum(bytes);
        if (mode==3) bytes[0]^=1;
        {
            std::ofstream out(root/"normal.png.normal.kbc",std::ios::binary);
            out.write(reinterpret_cast<const char*>(&header),sizeof header);
            out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
        }
        const auto handle=registry.GetOrAddTexture("normal.png",std::move(image));
        pipeline.UploadPendingGpuAssets();
        const auto gpu=pipeline.GetGpuTexture(handle);
        CHECK_VALID(ctx,gpu);
        CHECK_EQ(ctx,registry.IsGpuNormalBC5(gpu),mode==0);
        CHECK_EQ(ctx,device.format,mode==0?Format::BC5_UNORM:Format::RGBA8_UNORM);
        const std::vector<size_t> compressed{64,16,16,16},original{256,64,16,4};
        CHECK(ctx,device.uploaded==(mode==0?compressed:original));
        CHECK_EQ(ctx,registry.textures.Get(handle)->pixelData.size(),340u);
    }
    fs::remove(root/"normal.png.normal.kbc");
    fs::remove(root);
}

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
static void TestTexturePrefetchFeedsLoadTexture(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "krom_texture_prefetch_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);
    // Every write gets its own time stamp, 10 s after the one before: two
    // writes close together can otherwise end up with the same one.
    const auto stampBase = fs::file_time_type::clock::now();
    int writes = 0;
    const auto writeTex = [&](const std::string& name, int red) {
        {
            std::ofstream out(root / name);
            out << "16 16\n";
            for (int i = 0; i < 256; ++i)
                out << red << ' ' << i << " 7 255\n";
        }
        fs::last_write_time(root / name, stampBase + std::chrono::seconds(10 * ++writes));
    };
    std::vector<std::string> names;
    for (int i = 0; i < 6; ++i)
    {
        names.push_back("t" + std::to_string(i) + ".tex");
        writeTex(names.back(), 10 * i);
    }
    const auto waitDone = [](AssetPipeline& pipeline, const std::string& name, TextureLoadRole role) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (pipeline.IsTexturePrefetchPending(name, role) && std::chrono::steady_clock::now() < until)
            std::this_thread::yield();
        return !pipeline.IsTexturePrefetchPending(name, role);
    };

    // Reference: the same files loaded without a pool.
    AssetRegistry referenceRegistry;
    AssetPipeline reference(referenceRegistry);
    reference.SetAssetRoot(root);

    jobs::JobSystem pool;
    pool.Initialize(2u);
    AssetRegistry registry;
    {
        AssetPipeline pipeline(registry);
        pipeline.SetAssetRoot(root);
        pipeline.SetJobSystem(&pool);

        // Prefetched results are what LoadTexture hands out, without loading again.
        pipeline.PrefetchTextures(names);
        for (const std::string& name : names)
        {
            CHECK(ctx, waitDone(pipeline, name, TextureLoadRole::Auto));
            pipeline.ResetTextureLoadTimings();
            const TextureHandle handle = pipeline.LoadTexture(name);
            const TextureHandle expected = reference.LoadTexture(name);
            CHECK_VALID(ctx, handle);
            CHECK_VALID(ctx, expected);
            const TextureAsset* texture = registry.textures.Get(handle);
            const TextureAsset* expectedTexture = referenceRegistry.textures.Get(expected);
            CHECK(ctx, texture && expectedTexture);
            if (!texture || !expectedTexture)
                continue;
            CHECK(ctx, texture->state == AssetState::Loaded);
            CHECK_EQ(ctx, texture->mipLevels, expectedTexture->mipLevels);
            CHECK(ctx, texture->pixelData == expectedTexture->pixelData);
            CHECK_EQ(ctx, texture->lastModifiedTimestamp, expectedTexture->lastModifiedTimestamp);
            CHECK_EQ(ctx, pipeline.GetTextureLoadTimings().readMs + pipeline.GetTextureLoadTimings().processMs, 0.0);
        }
        CHECK_GT(ctx, pipeline.GetTexturePrefetchTimings().readMs + pipeline.GetTexturePrefetchTimings().processMs, 0.0);

        // A file changed after its prefetch: LoadTexture reads the new content.
        writeTex(names[0], 200);
        pipeline.PrefetchTextures({ names[0] });
        CHECK(ctx, waitDone(pipeline, names[0], TextureLoadRole::Auto));
        writeTex(names[0], 99);
        const TextureHandle changed = pipeline.LoadTexture(names[0]);
        const TextureAsset* changedTexture = registry.textures.Get(changed);
        CHECK(ctx, changedTexture && !changedTexture->pixelData.empty());
        if (changedTexture && !changedTexture->pixelData.empty())
            CHECK_EQ(ctx, static_cast<int>(changedTexture->pixelData[0]), 99);

        // Cancelled prefetches are not pending; a pipeline destroyed with work in
        // flight waits for it.
        pipeline.PrefetchTextures(names, TextureLoadRole::NormalMap);
        pipeline.CancelTexturePrefetch();
        for (const std::string& name : names)
            CHECK(ctx, !pipeline.IsTexturePrefetchPending(name, TextureLoadRole::NormalMap));
        pipeline.PrefetchTextures(names, TextureLoadRole::LinearData);
    }

    // Without a parallel pool nothing is queued.
    AssetRegistry noPoolRegistry;
    AssetPipeline noPool(noPoolRegistry);
    noPool.SetAssetRoot(root);
    noPool.PrefetchTextures(names);
    CHECK(ctx, !noPool.IsTexturePrefetchPending(names[0], TextureLoadRole::Auto));

    pool.Shutdown();
    fs::remove_all(root, ec);
}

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
    for (size_t i = 2; i < sm.positions.size(); i += 3) sm.positions[i] = 0.5f;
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
    CHECK_EQ(ctx, hit.submeshIndex, 1u);
    CHECK(ctx, hit.distance >= 0.49f && hit.distance <= 0.51f);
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
    CHECK_EQ(ctx, fallbackHit.submeshIndex, UINT32_MAX);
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

// Scenes register the meshes of a bundle ("model.glb#mesh/0") from ImportBundle:
// a submesh big enough gets meshlets there as on every other load path, a small
// one does not.
static void TestImportBundleBuildsMeshlets(test::TestContext& ctx)
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "krom_gltf_bundle_meshlets_test";
    std::error_code cleanupError;
    fs::remove_all(root, cleanupError);
    fs::create_directories(root);

    // Mesh 0: 24 x 24 quad grid (1152 triangles); mesh 1: one triangle.
    constexpr uint32_t kGrid = 24u;
    std::vector<float> positions;
    std::vector<uint32_t> indices;
    for (uint32_t y = 0u; y <= kGrid; ++y)
        for (uint32_t x = 0u; x <= kGrid; ++x)
            positions.insert(positions.end(), { static_cast<float>(x), static_cast<float>(y), 0.0f });
    for (uint32_t y = 0u; y < kGrid; ++y)
        for (uint32_t x = 0u; x < kGrid; ++x)
        {
            const uint32_t i = y * (kGrid + 1u) + x;
            indices.insert(indices.end(), { i, i + 1u, i + kGrid + 2u, i, i + kGrid + 2u, i + kGrid + 1u });
        }
    const uint32_t gridVertices = static_cast<uint32_t>(positions.size() / 3u);
    const uint32_t gridIndices = static_cast<uint32_t>(indices.size());
    positions.insert(positions.end(), { 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f });
    indices.insert(indices.end(), { 0u, 1u, 2u });
    const size_t positionBytes = positions.size() * sizeof(float);
    const size_t gridPositionBytes = static_cast<size_t>(gridVertices) * 3u * sizeof(float);
    const size_t gridIndexBytes = static_cast<size_t>(gridIndices) * sizeof(uint32_t);
    {
        std::ofstream bin(root / "mesh.bin", std::ios::binary);
        bin.write(reinterpret_cast<const char*>(positions.data()), static_cast<std::streamsize>(positionBytes));
        bin.write(reinterpret_cast<const char*>(indices.data()),
                  static_cast<std::streamsize>(indices.size() * sizeof(uint32_t)));
    }
    {
        std::ofstream out(root / "mesh.gltf");
        out << "{\n  \"asset\": { \"version\": \"2.0\" },\n"
            << "  \"buffers\": [ { \"uri\": \"mesh.bin\", \"byteLength\": "
            << positionBytes + indices.size() * sizeof(uint32_t) << " } ],\n"
            << "  \"bufferViews\": [\n"
            << "    { \"buffer\": 0, \"byteOffset\": 0, \"byteLength\": " << gridPositionBytes << " },\n"
            << "    { \"buffer\": 0, \"byteOffset\": " << gridPositionBytes << ", \"byteLength\": 36 },\n"
            << "    { \"buffer\": 0, \"byteOffset\": " << positionBytes << ", \"byteLength\": " << gridIndexBytes << " },\n"
            << "    { \"buffer\": 0, \"byteOffset\": " << positionBytes + gridIndexBytes << ", \"byteLength\": 12 }\n"
            << "  ],\n  \"accessors\": [\n"
            << "    { \"bufferView\": 0, \"componentType\": 5126, \"count\": " << gridVertices
            << ", \"type\": \"VEC3\", \"min\": [0,0,0], \"max\": [" << kGrid << "," << kGrid << ",0] },\n"
            << "    { \"bufferView\": 1, \"componentType\": 5126, \"count\": 3, \"type\": \"VEC3\", \"min\": [0,0,0], \"max\": [1,1,0] },\n"
            << "    { \"bufferView\": 2, \"componentType\": 5125, \"count\": " << gridIndices << ", \"type\": \"SCALAR\" },\n"
            << "    { \"bufferView\": 3, \"componentType\": 5125, \"count\": 3, \"type\": \"SCALAR\" }\n"
            << "  ],\n  \"meshes\": [\n"
            << "    { \"primitives\": [ { \"attributes\": { \"POSITION\": 0 }, \"indices\": 2 } ] },\n"
            << "    { \"primitives\": [ { \"attributes\": { \"POSITION\": 1 }, \"indices\": 3 } ] }\n"
            << "  ],\n  \"nodes\": [ { \"mesh\": 0 }, { \"mesh\": 1 } ],\n"
            << "  \"scene\": 0,\n  \"scenes\": [ { \"nodes\": [0, 1] } ]\n}\n";
    }

    AssetRegistry registry;
    AssetPipeline pipeline(registry);
    pipeline.RegisterMeshImporter(std::make_unique<GltfImporter>());
    const ImportedAssetBundle bundle = pipeline.ImportBundle(PathToUtf8(root / "mesh.gltf"));
    CHECK(ctx, bundle.Ok());
    CHECK_EQ(ctx, bundle.meshes.size(), size_t(2u));
    if (bundle.meshes.size() == 2u && bundle.meshes[0].submeshes.size() == 1u &&
        bundle.meshes[1].submeshes.size() == 1u)
    {
        const SubMeshData& grid = bundle.meshes[0].submeshes[0];
        CHECK_EQ(ctx, grid.indices.size(), size_t(gridIndices));
        CHECK(ctx, !grid.meshlets.Empty());
        uint32_t triangles = 0u;
        for (const Meshlet& m : grid.meshlets.meshlets)
            triangles += m.triangleCount;
        CHECK_EQ(ctx, triangles, gridIndices / 3u);
        CHECK_EQ(ctx, grid.meshlets.bounds.size(), grid.meshlets.meshlets.size());
        CHECK(ctx, bundle.meshes[1].submeshes[0].meshlets.Empty());
    }
    else
        CHECK(ctx, false);
    fs::remove_all(root, cleanupError);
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
    suite.Add("Prepared texture layouts and fallback", TestPreparedTextures)
        .Add("AssetPipelineLoadAndReload", TestAssetPipelineLoadAndReload)
        .Add("Texture mip chain matches the per-channel reference", TestTextureMipChainMatchesPerChannelReference)
        .Add("HDR texture half conversion matches the reference", TestHdrTextureHalfConversionMatchesReference)
        .Add("Shader caches build through the pool", TestShaderCachesBuildThroughPool)
        .Add("Texture prefetch feeds LoadTexture", TestTexturePrefetchFeedsLoadTexture)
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
        .Add("AssetPipeline glTF materialHandles registered", TestAssetPipelineGltfMaterialHandlesRegistered)
        .Add("ImportBundle builds meshlets for big submeshes", TestImportBundleBuildsMeshlets);
    return suite.Run();
}
